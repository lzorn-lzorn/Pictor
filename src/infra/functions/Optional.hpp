//
// Optional.hpp — infra::Optional：C++23 std::optional 的完整等价实现
//
// 本文件完全自包含（仅依赖标准库头文件），可单独 #include 使用，无需任何
// 项目内其他头文件。infra 其余代码统一使用 std::optional；本头文件保留
// infra::Optional / nullopt / make_optional 等作为可独立使用的等价实现。
//
// API 与 C++23 标准 std::optional 完全一致 —— 类型成员、构造/赋值/观测、
// 单子操作(transform / and_then / or_else)、全套比较运算符、swap、
// make_optional、nullopt / in_place / bad_optional_access、std::hash 特化、
// 推导指引。
//

#ifndef INFRA_FUNCTIONS_OPTIONAL_HPP
#define INFRA_FUNCTIONS_OPTIONAL_HPP
#pragma once

#include <concepts>
#include <cstddef>       // size_t
#include <exception>     // std::exception / std::terminate
#include <functional>    // std::hash / std::invoke
#include <initializer_list>
#include <memory>        // std::addressof / std::construct_at
#include <type_traits>
#include <utility>       // std::forward / std::move / std::declval / std::in_place

// 本文件保持自包含(不引入项目内头文件), 因此自行检测异常支持:
// 关闭异常(-fno-exceptions)时 value() 的空值解引用改为 std::terminate,
// 与异常开启时的 bad_optional_access 抛出语义一样"绝不静默继续"。
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#  define INFRA_OPTIONAL_HAS_EXCEPTIONS 1
#else
#  define INFRA_OPTIONAL_HAS_EXCEPTIONS 0
#endif

namespace infra {

// --------------------------------------------------------------------------
// nullopt_t / nullopt —— 空值标记(与 std::nullopt_t 同构: 显式私有标记构造,
// 不可默认构造; 只能由 nullopt 或拷贝获得)。
// --------------------------------------------------------------------------
struct nullopt_t {
    explicit constexpr nullopt_t(int) {}
};
constexpr nullopt_t nullopt = nullopt_t(0);

// --------------------------------------------------------------------------
// in_place_t / in_place —— 直接复用标准库标记, 与 std::in_place 互操作。
// --------------------------------------------------------------------------
using in_place_t = std::in_place_t;
using std::in_place;

// --------------------------------------------------------------------------
// bad_optional_access —— 空值解引用 value() 时抛出(std::exception 派生)。
// --------------------------------------------------------------------------
class bad_optional_access : public std::exception {
public:
    bad_optional_access() noexcept = default;
    [[nodiscard]] const char *what() const noexcept override { return "bad optional access"; }
};

namespace impl {

// ---- 空值解引用的统一失败出口: 有异常抛 bad_optional_access, 无异常 terminate ----
[[noreturn]] inline void throwBadOptionalAccessValue() {
#if INFRA_OPTIONAL_HAS_EXCEPTIONS
    throw bad_optional_access();
#else
    std::terminate();
#endif
}

// ---- 比较表达式可检测性(约束比较运算符的 concept) ----
template <typename L, typename R>
concept EqualityComparable = requires(const L &Lhs, const R &Rhs) {
    bool(Lhs == Rhs);
};

template <typename L, typename R>
concept LessComparable = requires(const L &Lhs, const R &Rhs) {
    bool(Lhs < Rhs);
};

template <typename L, typename R>
concept LessEqualComparable = requires(const L &Lhs, const R &Rhs) {
    bool(Lhs <= Rhs);
};

template <typename L, typename R>
concept GreaterEqualComparable = requires(const L &Lhs, const R &Rhs) {
    bool(Lhs >= Rhs);
};

// ---- 存储: 按 T 是否可平凡析构分派 ----
// @notice 与 libstdc++ / libc++ 一致: Optional<T> 的析构平凡性跟随 T;
//         union 让 operator* 等观测器无需 reinterpret_cast(可直接 constexpr)。
struct empty_byte {};

template <typename Ty, bool = std::is_trivially_destructible_v<Ty> >
struct OptionalStorage {
    union {
        empty_byte Empty;
        Ty Value;
    };
    bool HasValue;

    constexpr OptionalStorage() noexcept
        : Empty(), HasValue(false) {}

    ~OptionalStorage() {
        if (this->HasValue)
            this->Value.~Ty();
    }
};

template <typename Ty>
struct OptionalStorage<Ty, true> {
    union {
        empty_byte Empty;
        Ty Value;
    };
    bool HasValue;

    constexpr OptionalStorage() noexcept
        : Empty(), HasValue(false) {}
    // 平凡析构: 不声明析构函数, 隐式析构即平凡。
};

} // namespace impl

// ========================================================================== //
// Optional —— C++23 std::optional 的完整等价实现                              //
// ========================================================================== //
template <typename Ty>
class Optional : private impl::OptionalStorage<Ty> {
    static_assert(!std::is_same_v<std::remove_cv_t<Ty>, nullopt_t>,
                  "infra::Optional: 不能包装 nullopt_t");
    static_assert(!std::is_same_v<std::remove_cv_t<Ty>, in_place_t>,
                  "infra::Optional: 不能包装 in_place_t");
    static_assert(!std::is_reference_v<Ty>,
                  "infra::Optional: 不支持引用类型");
    static_assert(!std::is_array_v<Ty>,
                  "infra::Optional: 不支持数组类型");

public:
    using value_type = Ty;

    // (1) 默认构造(空)
    constexpr Optional() noexcept
        : impl::OptionalStorage<Ty>() {}

    // (2) 空值标记构造
    constexpr Optional(nullopt_t) noexcept
        : impl::OptionalStorage<Ty>() {}

    // (3) 拷贝构造(与标准一致: 仅当 Ty 可拷贝构造时参与重载)
    constexpr Optional(const Optional &Other)
        requires std::copy_constructible<Ty>
        : impl::OptionalStorage<Ty>() {
        if (Other.HasValue) {
            construct(*Other);
            this->HasValue = true;
        }
    }

    // (4) 移动构造(不重置源对象, 与标准一致: 源保持已置值、值为移出状态)
    constexpr Optional(Optional &&Other) noexcept(
        std::is_nothrow_move_constructible_v<Ty>)
        : impl::OptionalStorage<Ty>() {
        if (Other.HasValue) {
            construct(std::move(*Other));
            this->HasValue = true;
        }
    }

    // (5) 值转换构造 —— 条件显式(与标准一致):
    //     可隐式转换则隐式, 否则显式。U 默认 Ty 以便支持花括号初始化列表
    //     直接推导(如 Optional<std::vector<int>> o({1, 2, 3}))。
    template <typename U = Ty>
        requires (!std::same_as<std::remove_cvref_t<U>, Optional> &&
                  !std::same_as<std::remove_cvref_t<U>, in_place_t> &&
                  std::constructible_from<Ty, U &&>)
    constexpr explicit(!std::is_convertible_v<U &&, Ty>) Optional(U &&Value)
        : impl::OptionalStorage<Ty>() {
        construct(std::forward<U>(Value));
        this->HasValue = true;
    }

    // (6) 转换拷贝/移动构造(从 Optional<U>)
    template <typename U>
        requires (std::constructible_from<Ty, const U &>)
    constexpr explicit(!std::is_convertible_v<const U &, Ty>)
    Optional(const Optional<U> &Other)
        : impl::OptionalStorage<Ty>() {
        if (Other.has_value()) {
            construct(*Other);
            this->HasValue = true;
        }
    }

    template <typename U>
        requires (std::constructible_from<Ty, U &&>)
    constexpr explicit(!std::is_convertible_v<U &&, Ty>)
    Optional(Optional<U> &&Other)
        : impl::OptionalStorage<Ty>() {
        if (Other.has_value()) {
            construct(std::move(*Other));
            this->HasValue = true;
        }
    }

    // (7) 原位构造
    template <typename... Args>
        requires (std::constructible_from<Ty, Args...>)
    constexpr explicit Optional(in_place_t, Args &&...Arguments)
        : impl::OptionalStorage<Ty>() {
        construct(std::forward<Args>(Arguments)...);
        this->HasValue = true;
    }

    // (8) 原位构造 + initializer_list
    template <typename U, typename... Args>
        requires (std::constructible_from<Ty, std::initializer_list<U> &, Args...>)
    constexpr explicit Optional(
        in_place_t, std::initializer_list<U> List, Args &&...Arguments)
        : impl::OptionalStorage<Ty>() {
        construct(List, std::forward<Args>(Arguments)...);
        this->HasValue = true;
    }

    // (9) 析构(平凡性跟随 T, 由存储基类分派)
    ~Optional() = default;

    // ----------------------------------------------------------------------
    // 赋值
    // ----------------------------------------------------------------------
    constexpr Optional &operator=(nullopt_t) noexcept {
        reset();
        return *this;
    }

    constexpr Optional &
    operator=(const Optional &Other) {
        if (this->HasValue) {
            if (Other.HasValue)
                this->Value = Other.Value;
            else
                reset();
        } else if (Other.HasValue) {
            construct(Other.Value);
            this->HasValue = true;
        }
        return *this;
    }

    constexpr Optional &
    operator=(Optional &&Other) noexcept(
        std::is_nothrow_move_constructible_v<Ty> &&
        std::is_nothrow_move_assignable_v<Ty>) {
        if (this->HasValue) {
            if (Other.HasValue)
                this->Value = std::move(Other.Value);
            else
                reset();
        } else if (Other.HasValue) {
            construct(std::move(Other.Value));
            this->HasValue = true;
        }
        return *this;
    }

    template <typename U = Ty>
        requires (!std::same_as<std::remove_cvref_t<U>, Optional> &&
                  !std::same_as<std::remove_cvref_t<U>, in_place_t> &&
                  std::constructible_from<Ty, U &&> &&
                  std::assignable_from<Ty &, U &&>)
    constexpr Optional &operator=(U &&Value) {
        if (this->HasValue) {
            this->Value = std::forward<U>(Value);
        } else {
            construct(std::forward<U>(Value));
            this->HasValue = true;
        }
        return *this;
    }

    template <typename U>
        requires (std::constructible_from<Ty, const U &> &&
                  std::assignable_from<Ty &, const U &>)
    constexpr Optional &
    operator=(const Optional<U> &Other) {
        // @notice 跨实例化不能直接访问 Optional<U> 的私有存储, 统一走公开 API。
        if (this->HasValue) {
            if (Other.has_value())
                this->Value = Other.value();
            else
                reset();
        } else if (Other.has_value()) {
            construct(Other.value());
            this->HasValue = true;
        }
        return *this;
    }

    template <typename U>
        requires (std::constructible_from<Ty, U &&> &&
                  std::assignable_from<Ty &, U &&>)
    constexpr Optional &
    operator=(Optional<U> &&Other) {
        if (this->HasValue) {
            if (Other.has_value())
                this->Value = std::move(Other).value();
            else
                reset();
        } else if (Other.has_value()) {
            construct(std::move(Other).value());
            this->HasValue = true;
        }
        return *this;
    }

    // ----------------------------------------------------------------------
    // 修改器
    // ----------------------------------------------------------------------
    template <typename... Args>
    constexpr Ty &emplace(Args &&...Arguments) {
        reset();
        construct(std::forward<Args>(Arguments)...);
        this->HasValue = true;
        return this->Value;
    }

    template <typename U, typename... Args>
    constexpr Ty &
    emplace(std::initializer_list<U> List, Args &&...Arguments) {
        reset();
        construct(List, std::forward<Args>(Arguments)...);
        this->HasValue = true;
        return this->Value;
    }

    constexpr void reset() noexcept {
        if (this->HasValue) {
            this->Value.~Ty();
            this->HasValue = false;
        }
    }

    constexpr void swap(Optional &Other) noexcept(
        std::is_nothrow_move_constructible_v<Ty> &&
        noexcept(std::swap(std::declval<Ty &>(), std::declval<Ty &>()))) {
        if (this->HasValue) {
            if (Other.HasValue) {
                using std::swap;
                swap(this->Value, Other.Value);
            } else {
                Other.construct(std::move(this->Value));
                Other.HasValue = true;
                this->Value.~Ty();
                this->HasValue = false;
            }
        } else if (Other.HasValue) {
            construct(std::move(Other.Value));
            this->HasValue = true;
            Other.Value.~Ty();
            Other.HasValue = false;
        }
    }

    // ----------------------------------------------------------------------
    // 观测器
    // ----------------------------------------------------------------------
    [[nodiscard]] constexpr bool has_value() const noexcept { return this->HasValue; }
    constexpr explicit operator bool() const noexcept { return this->HasValue; }

    constexpr Ty *operator->() noexcept {
        return std::addressof(this->Value);
    }
    constexpr const Ty *operator->() const noexcept {
        return std::addressof(this->Value);
    }

    constexpr Ty &operator*() & noexcept { return this->Value; }
    constexpr const Ty &operator*() const & noexcept { return this->Value; }
    constexpr Ty &&operator*() && noexcept {
        return std::move(this->Value);
    }
    constexpr const Ty &&operator*() const && noexcept {
        return std::move(this->Value);
    }

    constexpr Ty &value() & {
        if (!this->HasValue)
            impl::throwBadOptionalAccessValue();
        return this->Value;
    }
    constexpr const Ty &value() const & {
        if (!this->HasValue)
            impl::throwBadOptionalAccessValue();
        return this->Value;
    }
    constexpr Ty &&value() && {
        if (!this->HasValue)
            impl::throwBadOptionalAccessValue();
        return std::move(this->Value);
    }
    constexpr const Ty &&value() const && {
        if (!this->HasValue)
            impl::throwBadOptionalAccessValue();
        return std::move(this->Value);
    }

    template <typename U>
    constexpr Ty value_or(U &&Default) const & {
        return this->HasValue ? this->Value : static_cast<Ty>(std::forward<U>(Default));
    }
    template <typename U>
    constexpr Ty value_or(U &&Default) && {
        return this->HasValue ? std::move(this->Value)
                    : static_cast<Ty>(std::forward<U>(Default));
    }

    // ----------------------------------------------------------------------
    // C++23 单子操作(P0798R8)
    // ----------------------------------------------------------------------
    // transform: 已置值则对值应用 f 并包装结果, 否则返回空。
    template <typename F>
    constexpr auto transform(F &&Fn) &
        -> Optional<std::remove_cv_t<std::invoke_result_t<F &, Ty &> > > {
        using Result = Optional<std::remove_cv_t<std::invoke_result_t<F &, Ty &> > >;
        if (!this->HasValue)
            return nullopt;
        return Result(std::invoke(std::forward<F>(Fn), this->Value));
    }

    template <typename F>
    constexpr auto transform(F &&Fn) const &
        -> Optional<std::remove_cv_t<std::invoke_result_t<F &, const Ty &> > > {
        using Result = Optional<std::remove_cv_t<std::invoke_result_t<F &, const Ty &> > >;
        if (!this->HasValue)
            return nullopt;
        return Result(std::invoke(std::forward<F>(Fn), this->Value));
    }

    template <typename F>
    constexpr auto transform(F &&Fn) &&
        -> Optional<std::remove_cv_t<std::invoke_result_t<F, Ty> > > {
        using Result = Optional<std::remove_cv_t<std::invoke_result_t<F, Ty> > >;
        if (!this->HasValue)
            return nullopt;
        return Result(
            std::invoke(std::forward<F>(Fn), std::move(this->Value)));
    }

    template <typename F>
    constexpr auto transform(F &&Fn) const &&
        -> Optional<std::remove_cv_t<std::invoke_result_t<F, const Ty> > > {
        using Result = Optional<std::remove_cv_t<std::invoke_result_t<F, const Ty> > >;
        if (!this->HasValue)
            return nullopt;
        return Result(
            std::invoke(std::forward<F>(Fn), std::move(this->Value)));
    }

    // and_then: f 返回 Optional<U>; 已置值则直接返回 f 的结果, 否则返回空。
    template <typename F>
    constexpr auto and_then(F &&Fn) &
        -> std::remove_cvref_t<std::invoke_result_t<F &, Ty &> > {
        if (!this->HasValue)
            return nullopt;
        return std::invoke(std::forward<F>(Fn), this->Value);
    }

    template <typename F>
    constexpr auto and_then(F &&Fn) const &
        -> std::remove_cvref_t<std::invoke_result_t<F &, const Ty &> > {
        if (!this->HasValue)
            return nullopt;
        return std::invoke(std::forward<F>(Fn), this->Value);
    }

    template <typename F>
    constexpr auto and_then(F &&Fn) &&
        -> std::remove_cvref_t<std::invoke_result_t<F, Ty> > {
        if (!this->HasValue)
            return nullopt;
        return std::invoke(std::forward<F>(Fn), std::move(this->Value));
    }

    template <typename F>
    constexpr auto and_then(F &&Fn) const &&
        -> std::remove_cvref_t<std::invoke_result_t<F, const Ty> > {
        if (!this->HasValue)
            return nullopt;
        return std::invoke(std::forward<F>(Fn), std::move(this->Value));
    }

    // or_else: 已置值则返回 *this, 否则返回 f()(须返回 Optional<Ty>)。
    template <typename F>
    constexpr Optional<Ty> or_else(F &&Fn) const & {
        return this->HasValue ? *this : std::forward<F>(Fn)();
    }
    template <typename F>
    constexpr Optional<Ty> or_else(F &&Fn) && {
        return this->HasValue ? std::move(*this) : std::forward<F>(Fn)();
    }

private:
    // 原位构造 T(直接作用于存储 union 的地址, 语义同 std::construct_at).
    // constexpr: std::construct_at 自 C++20 起为 constexpr, 使值构造路径可在
    // 常量求值中使用(与 std::optional 的 constexpr 值构造对齐).
    template <typename... Args>
    constexpr void construct(Args &&...Arguments) {
        std::construct_at(std::addressof(this->Value),
                          std::forward<Args>(Arguments)...);
    }
};

// ========================================================================== //
// 比较运算符(与 C++17/23 标准 [optional.relops] 一一对应)                      //
// ========================================================================== //
// ---- optional 与 optional ----
template <typename Ty, typename Uy>
    requires impl::EqualityComparable<Ty, Uy>
constexpr bool operator==(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Lhs) == static_cast<bool>(Rhs) &&
           (!static_cast<bool>(Lhs) || *Lhs == *Rhs);
}

template <typename Ty, typename Uy>
    requires impl::EqualityComparable<Ty, Uy>
constexpr bool operator!=(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return !(Lhs == Rhs);
}

template <typename Ty, typename Uy>
    requires impl::LessComparable<Ty, Uy>
constexpr bool operator<(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) && (!static_cast<bool>(Lhs) || *Lhs < *Rhs);
}

template <typename Ty, typename Uy>
    requires impl::LessComparable<Uy, Ty>
constexpr bool operator>(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Lhs) && (!static_cast<bool>(Rhs) || *Rhs < *Lhs);
}

template <typename Ty, typename Uy>
    requires impl::LessComparable<Uy, Ty>
constexpr bool operator<=(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return !(Rhs < Lhs);
}

template <typename Ty, typename Uy>
    requires impl::LessComparable<Ty, Uy>
constexpr bool operator>=(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return !(Lhs < Rhs);
}

// ---- optional 与 nullopt ----
template <typename Ty>
constexpr bool operator==(const Optional<Ty> &Lhs, nullopt_t) noexcept {
    return !Lhs;
}
template <typename Ty>
constexpr bool operator==(nullopt_t, const Optional<Ty> &Rhs) noexcept {
    return !Rhs;
}
template <typename Ty>
constexpr bool operator!=(const Optional<Ty> &Lhs, nullopt_t) noexcept {
    return static_cast<bool>(Lhs);
}
template <typename Ty>
constexpr bool operator!=(nullopt_t, const Optional<Ty> &Rhs) noexcept {
    return static_cast<bool>(Rhs);
}
template <typename Ty>
constexpr bool operator<(const Optional<Ty> &, nullopt_t) noexcept {
    return false;
}
template <typename Ty>
constexpr bool operator<(nullopt_t, const Optional<Ty> &Rhs) noexcept {
    return static_cast<bool>(Rhs);
}
template <typename Ty>
constexpr bool operator>(const Optional<Ty> &Lhs, nullopt_t) noexcept {
    return static_cast<bool>(Lhs);
}
template <typename Ty>
constexpr bool operator>(nullopt_t, const Optional<Ty> &) noexcept {
    return false;
}
template <typename Ty>
constexpr bool operator<=(const Optional<Ty> &Lhs, nullopt_t) noexcept {
    return !Lhs;
}
template <typename Ty>
constexpr bool operator<=(nullopt_t, const Optional<Ty> &) noexcept {
    return true;
}
template <typename Ty>
constexpr bool operator>=(const Optional<Ty> &, nullopt_t) noexcept {
    return true;
}
template <typename Ty>
constexpr bool operator>=(nullopt_t, const Optional<Ty> &Rhs) noexcept {
    return !Rhs;
}

// ---- optional 与 T(双向) ----
template <typename Ty, typename Uy>
    requires impl::EqualityComparable<Ty, Uy>
constexpr bool operator==(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return static_cast<bool>(Lhs) && *Lhs == Rhs;
}
template <typename Ty, typename Uy>
    requires impl::EqualityComparable<Uy, Ty>
constexpr bool operator==(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) && Lhs == *Rhs;
}
template <typename Ty, typename Uy>
    requires impl::EqualityComparable<Ty, Uy>
constexpr bool operator!=(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return !(Lhs == Rhs);
}
template <typename Ty, typename Uy>
    requires impl::EqualityComparable<Uy, Ty>
constexpr bool operator!=(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return !(Lhs == Rhs);
}
template <typename Ty, typename Uy>
    requires impl::LessComparable<Ty, Uy>
constexpr bool operator<(const Optional<Ty> &Lhs, const Uy &Rhs) {
    // 空 < 任何值(标准 [optional.comp_with_t]: !x 时为 true)
    return static_cast<bool>(Lhs) ? *Lhs < Rhs : true;
}
template <typename Ty, typename Uy>
    requires impl::LessComparable<Ty, Uy>
constexpr bool operator<(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) ? Lhs < *Rhs : false;
}
template <typename Ty, typename Uy>
    requires impl::LessComparable<Uy, Ty>
constexpr bool operator>(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return static_cast<bool>(Lhs) ? Rhs < *Lhs : false;
}
template <typename Ty, typename Uy>
    requires impl::LessComparable<Uy, Ty>
constexpr bool operator>(const Ty &Lhs, const Optional<Uy> &Rhs) {
    // 任何值 > 空(标准 [optional.comp_with_t]: !x 时为 true)
    return static_cast<bool>(Rhs) ? *Rhs < Lhs : true;
}
template <typename Ty, typename Uy>
    requires impl::LessEqualComparable<Ty, Uy>
constexpr bool operator<=(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return !static_cast<bool>(Lhs) || *Lhs <= Rhs;
}
template <typename Ty, typename Uy>
    requires impl::LessEqualComparable<Ty, Uy>
constexpr bool operator<=(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) ? Lhs <= *Rhs : false;
}
template <typename Ty, typename Uy>
    requires impl::GreaterEqualComparable<Ty, Uy>
constexpr bool operator>=(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return !static_cast<bool>(Lhs) || *Lhs >= Rhs;
}
template <typename Ty, typename Uy>
    requires impl::GreaterEqualComparable<Ty, Uy>
constexpr bool operator>=(const Ty &Lhs, const Optional<Uy> &Rhs) {
    // 空 <= 任何值恒真(标准 [optional.comp_with_t]: !x 时为 true)
    return static_cast<bool>(Rhs) ? *Rhs >= Lhs : true;
}

// ========================================================================== //
// swap / make_optional                                                       //
// ========================================================================== //
template <typename Ty>
inline void swap(Optional<Ty> &Lhs, Optional<Ty> &Rhs) noexcept(
    noexcept(Lhs.swap(Rhs))) {
    Lhs.swap(Rhs);
}

template <typename Ty>
constexpr Optional<std::decay_t<Ty> >
make_optional(Ty &&Value) {
    return Optional<std::decay_t<Ty> >(std::forward<Ty>(Value));
}

template <typename Ty, typename... Args>
constexpr Optional<Ty> make_optional(Args &&...Arguments) {
    return Optional<Ty>(in_place, std::forward<Args>(Arguments)...);
}

template <typename Ty, typename U, typename... Args>
constexpr Optional<Ty>
make_optional(std::initializer_list<U> List, Args &&...Arguments) {
    return Optional<Ty>(in_place, List, std::forward<Args>(Arguments)...);
}

// ---- 小写别名与推导指引(便于按 std::optional 的拼写直接使用) ----
template <typename Ty>
using optional = Optional<Ty>;

template <typename Ty>
Optional(Ty) -> Optional<Ty>;

} // namespace infra

// ========================================================================== //
// std::hash 特化(与 C++17 标准一致: 空值哈希为固定值 0)                         //
// ========================================================================== //
namespace std {

template <typename Ty>
struct hash<infra::Optional<Ty> > {
    using result_type = size_t;
    using argument_type = infra::Optional<Ty>;

    result_type operator()(const argument_type &Value) const
        noexcept(noexcept(std::hash<std::remove_const_t<Ty> >()(
            std::declval<const Ty &>()))) {
        return static_cast<bool>(Value)
                   ? std::hash<std::remove_const_t<Ty> >()(*Value)
                   : result_type(0);
    }
};

} // namespace std

#endif // INFRA_FUNCTIONS_OPTIONAL_HPP
