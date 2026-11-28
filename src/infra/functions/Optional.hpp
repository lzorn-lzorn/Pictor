//
// Optional.hpp — 基于 C++11 完整实现 C++23 的 std::optional
//
// 设计目标:
//   * 与 C++23 标准 std::optional 的 API 完全一致 —— 类型成员、构造/赋值/观测、
//     单子操作(transform / and_then / or_else)、全套比较运算符、swap、
//     make_optional、nullopt / in_place / bad_optional_access、std::hash 特化、
//     推导指引。
//   * 全部代码以 C++11 语法书写: 条件 explicit 用 enable_if 双重重载表达;
//     constexpr 按语言级别分级降级(见文件头部宏); 存储按 libstdc++ 惯例使用
//     union + 空字节, 析构平凡性跟随 T(与标准一致)。
//
// 使用方式(经兼容层):
//   本文件包含 <infra/common/VersionCompatibility.hpp> 并复用其中的 compat
//   垫片(void_t / remove_cvref 等); VersionCompatibility.hpp 亦在末尾反向包含
//   本文件。infra::compat 下的别名由本文件末尾提供:
//     C++23:      compat::Optional<Ty> == std::optional<Ty>;
//     其余级别:    compat::Optional<Ty> == infra::Optional<Ty>。
//   单独 #include <infra/functions/Optional.hpp> 亦可用(自动先包含兼容层)。
//
// 参考实现: libstdc++ / libc++ 的 <optional>(接口与语义对齐, 按 C++11 语法重写)。
//

#ifndef INFRA_FUNCTIONS_OPTIONAL_HPP
#define INFRA_FUNCTIONS_OPTIONAL_HPP
#pragma once

#include <cstddef>           // size_t
#include <exception>         // std::exception(bad_optional_access 基类)
#include <functional>        // std::hash
#include <initializer_list>
#include <memory>            // std::addressof
#include <new>               // placement new
#include <type_traits>
#include <utility>           // std::forward / std::move / std::declval

#include <infra/common/VersionCompatibility.hpp>

// ========================================================================== //
// 语言级别(直接探测; 与 VersionCompatibility.hpp 的 PICTOR_HAS_* 一致)          //
// ========================================================================== //
// @notice MSVC 上 __cplusplus 受 /Zc:__cplusplus 影响, _MSVC_LANG 始终正确。
#if defined(_MSVC_LANG)
#  define OPTIONAL_CPP_LEVEL _MSVC_LANG
#else
#  define OPTIONAL_CPP_LEVEL __cplusplus
#endif

// @notice C++11 的 constexpr 仅支持单 return / 空函数体, 多语句实现须降级为
//         普通函数; C++14 起放宽后即可标记(与标准 std::optional 一致)。
#if OPTIONAL_CPP_LEVEL >= 201402L
#  define OPTIONAL_CONSTEXPR constexpr
#else
#  define OPTIONAL_CONSTEXPR
#endif

// @notice 涉及对象生命周期(placement new / 析构)的成员在 C++20 前无法作为常量
//         表达式求值, 按 libstdc++(_GLIBCXX20_CONSTEXPR)惯例仅在 C++20 起标记。
#if OPTIONAL_CPP_LEVEL >= 202002L
#  define OPTIONAL_CPP20_CONSTEXPR constexpr
#else
#  define OPTIONAL_CPP20_CONSTEXPR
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
// in_place_t / in_place —— 原位构造标记。标准库已提供时直接复用
// (与 std::in_place 互操作), 否则提供 C++11 等价定义。
// --------------------------------------------------------------------------
#if OPTIONAL_CPP_LEVEL >= 201703L
using in_place_t = std::in_place_t;
using std::in_place;
#else
struct in_place_t {
    explicit constexpr in_place_t() {}
};
constexpr in_place_t in_place = in_place_t();
#endif

// --------------------------------------------------------------------------
// bad_optional_access —— 空值解引用 value() 时抛出(std::exception 派生)。
// --------------------------------------------------------------------------
class bad_optional_access : public std::exception {
public:
    bad_optional_access() noexcept = default;
    NODISCARD const char *what() const noexcept override { return "bad optional access"; }
};

namespace detail {

// ---- 复用兼容层的 void_t / remove_cvref(单一来源, 见 VersionCompatibility.hpp) ----
using infra::compat::remove_cvref;
using infra::compat::void_t;

// ---- invoke / invoke_result(C++17 的 std::invoke; C++11/14 手写等价子集) ----
// @notice C++11 回退版不支持 reference_wrapper 包装参数; 单子操作主要面向
//         lambda / 函数对象, 该差异不影响常规用法。
#if OPTIONAL_CPP_LEVEL >= 201703L
using std::invoke;
#else
// 普通可调用对象
template <typename Callable, typename... Args>
auto invoke(Callable &&Fn, Args &&...Arguments)
    -> decltype(std::forward<Callable>(Fn)(std::forward<Args>(Arguments)...)) {
    return std::forward<Callable>(Fn)(std::forward<Args>(Arguments)...);
}

// 成员函数指针(对象/引用参数)
template <typename M, typename T, typename Obj, typename... Args>
auto invoke(M T::*Member, Obj &&Object, Args &&...Arguments)
    -> typename std::enable_if<
        std::is_base_of<T, typename std::decay<Obj>::type>::value,
        decltype((std::forward<Obj>(Object).*Member)(
            std::forward<Args>(Arguments)...))>::type {
    return (std::forward<Obj>(Object).*Member)(
        std::forward<Args>(Arguments)...);
}

// 成员函数指针(指针参数)
template <typename M, typename T, typename Obj, typename... Args>
auto invoke(M T::*Member, Obj *Object, Args &&...Arguments)
    -> decltype((Object->*Member)(std::forward<Args>(Arguments)...)) {
    return (Object->*Member)(std::forward<Args>(Arguments)...);
}

// 成员对象指针(对象/引用参数)
template <typename M, typename T, typename Obj>
auto invoke(M T::*Member, Obj &&Object)
    -> typename std::enable_if<
        std::is_base_of<T, typename std::decay<Obj>::type>::value,
        decltype(std::forward<Obj>(Object).*Member)>::type {
    return std::forward<Obj>(Object).*Member;
}

// 成员对象指针(指针参数)
template <typename M, typename T, typename Obj>
auto invoke(M T::*Member, Obj *Object) -> decltype(Object->*Member) {
    return Object->*Member;
}
#endif

// @notice 采用 std::result_of 风格的函数类型参数 + void_t 偏特化: 当调用
//         表达式不合法时主模板不含 type 成员, 使返回类型替换失败成为
//         SFINAE 而非硬错误(与 std::invoke_result 的检测语义一致)。
template <typename, typename = void>
struct invoke_result {};

template <typename F, typename... Args>
struct invoke_result<
    F(Args...),
    void_t<decltype(invoke(std::declval<F>(), std::declval<Args>()...))> > {
    using type = decltype(invoke(std::declval<F>(), std::declval<Args>()...));
};

// ---- 比较表达式可检测性(等价于标准对比较运算符的 Requires) ----
#define OPTIONAL_DEFINE_COMPARE_TRAIT(TraitName, Op)                  \
    template <typename L, typename R, typename = void>                       \
    struct TraitName : std::false_type {};                                   \
    template <typename L, typename R>                                        \
    struct TraitName<                                                        \
        L, R,                                                                \
        void_t<decltype(bool(std::declval<const L &>() Op                    \
                             std::declval<const R &>()))> >                  \
        : std::true_type {};

OPTIONAL_DEFINE_COMPARE_TRAIT(has_equal, ==)
OPTIONAL_DEFINE_COMPARE_TRAIT(has_less, <)
OPTIONAL_DEFINE_COMPARE_TRAIT(has_less_equal, <=)
OPTIONAL_DEFINE_COMPARE_TRAIT(has_greater_equal, >=)

#undef OPTIONAL_DEFINE_COMPARE_TRAIT

// ---- 存储: 按 T 是否可平凡析构分派 ----
// @notice 与 libstdc++ / libc++ 一致: Optional<T> 的析构平凡性跟随 T;
//         union 让 operator* 等观测器无需 reinterpret_cast(可直接 constexpr)。
struct empty_byte {};

template <typename Ty, bool = std::is_trivially_destructible<Ty>::value>
struct OptionalStorage {
    union {
        empty_byte Empty;
        Ty Value;
    };
    bool HasValue;

    OPTIONAL_CONSTEXPR OptionalStorage() noexcept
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

    OPTIONAL_CONSTEXPR OptionalStorage() noexcept
        : Empty(), HasValue(false) {}
    // 平凡析构: 不声明析构函数, 隐式析构即平凡。
};

} // namespace detail

// ========================================================================== //
// Optional —— C++23 std::optional 的完整等价实现                              //
// ========================================================================== //
template <typename Ty>
class Optional : private detail::OptionalStorage<Ty> {
    static_assert(!std::is_same<typename std::remove_cv<Ty>::type, nullopt_t>::value,
                  "infra::Optional: 不能包装 nullopt_t");
    static_assert(!std::is_same<typename std::remove_cv<Ty>::type, in_place_t>::value,
                  "infra::Optional: 不能包装 in_place_t");
    static_assert(!std::is_reference<Ty>::value,
                  "infra::Optional: 不支持引用类型");
    static_assert(!std::is_array<Ty>::value,
                  "infra::Optional: 不支持数组类型");

public:
    using value_type = Ty;

    // (1) 默认构造(空)
    OPTIONAL_CONSTEXPR Optional() noexcept
        : detail::OptionalStorage<Ty>() {}

    // (2) 空值标记构造
    OPTIONAL_CONSTEXPR Optional(nullopt_t) noexcept
        : detail::OptionalStorage<Ty>() {}

    // (3) 拷贝构造
    OPTIONAL_CPP20_CONSTEXPR Optional(const Optional &Other)
        : detail::OptionalStorage<Ty>() {
        if (Other.HasValue) {
            construct(*Other);
            this->HasValue = true;
        }
    }

    // (4) 移动构造(不重置源对象, 与标准一致: 源保持已置值、值为移出状态)
    OPTIONAL_CPP20_CONSTEXPR
    Optional(Optional &&Other) noexcept(
        std::is_nothrow_move_constructible<Ty>::value)
        : detail::OptionalStorage<Ty>() {
        if (Other.HasValue) {
            construct(std::move(*Other));
            this->HasValue = true;
        }
    }

    // (5) 值转换构造 —— 等价于标准的 explicit(见下) 条件显式:
    //     可隐式转换则隐式, 否则显式。U 默认 Ty 以便支持花括号初始化列表
    //     直接推导(如 Optional<std::vector<int>> o({1, 2, 3}))。
    template <typename U = Ty,
              typename std::enable_if<
                  !std::is_same<typename detail::remove_cvref<U>::type,
                                Optional>::value &&
                      !std::is_same<typename detail::remove_cvref<U>::type,
                                    in_place_t>::value &&
                      std::is_constructible<Ty, U &&>::value &&
                      std::is_convertible<U &&, Ty>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR Optional(U &&Value)
        : detail::OptionalStorage<Ty>() {
        construct(std::forward<U>(Value));
        this->HasValue = true;
    }

    template <typename U,
              typename std::enable_if<
                  !std::is_same<typename detail::remove_cvref<U>::type,
                                Optional>::value &&
                      !std::is_same<typename detail::remove_cvref<U>::type,
                                    in_place_t>::value &&
                      std::is_constructible<Ty, U &&>::value &&
                      !std::is_convertible<U &&, Ty>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR explicit Optional(U &&Value)
        : detail::OptionalStorage<Ty>() {
        construct(std::forward<U>(Value));
        this->HasValue = true;
    }

    // (6) 转换拷贝/移动构造(从 Optional<U>)
    template <typename U,
              typename std::enable_if<
                  std::is_constructible<Ty, const U &>::value &&
                      std::is_convertible<const U &, Ty>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR Optional(const Optional<U> &Other)
        : detail::OptionalStorage<Ty>() {
        if (Other.has_value()) {
            construct(*Other);
            this->HasValue = true;
        }
    }

    template <typename U,
              typename std::enable_if<
                  std::is_constructible<Ty, const U &>::value &&
                      !std::is_convertible<const U &, Ty>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR explicit Optional(const Optional<U> &Other)
        : detail::OptionalStorage<Ty>() {
        if (Other.has_value()) {
            construct(*Other);
            this->HasValue = true;
        }
    }

    template <typename U,
              typename std::enable_if<
                  std::is_constructible<Ty, U &&>::value &&
                      std::is_convertible<U &&, Ty>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR Optional(Optional<U> &&Other)
        : detail::OptionalStorage<Ty>() {
        if (Other.has_value()) {
            construct(std::move(*Other));
            this->HasValue = true;
        }
    }

    template <typename U,
              typename std::enable_if<
                  std::is_constructible<Ty, U &&>::value &&
                      !std::is_convertible<U &&, Ty>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR explicit Optional(Optional<U> &&Other)
        : detail::OptionalStorage<Ty>() {
        if (Other.has_value()) {
            construct(std::move(*Other));
            this->HasValue = true;
        }
    }

    // (7) 原位构造
    template <typename... Args,
              typename std::enable_if<
                  std::is_constructible<Ty, Args &&...>::value, int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR explicit Optional(in_place_t,
                                                      Args &&...Arguments)
        : detail::OptionalStorage<Ty>() {
        construct(std::forward<Args>(Arguments)...);
        this->HasValue = true;
    }

    // (8) 原位构造 + initializer_list
    template <typename U, typename... Args,
              typename std::enable_if<
                  std::is_constructible<Ty, std::initializer_list<U> &,
                                        Args &&...>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR explicit Optional(
        in_place_t, std::initializer_list<U> List, Args &&...Arguments)
        : detail::OptionalStorage<Ty>() {
        construct(List, std::forward<Args>(Arguments)...);
        this->HasValue = true;
    }

    // (9) 析构(平凡性跟随 T, 由存储基类分派)
    ~Optional() = default;

    // ----------------------------------------------------------------------
    // 赋值
    // ----------------------------------------------------------------------
    OPTIONAL_CPP20_CONSTEXPR Optional &operator=(nullopt_t) noexcept {
        reset();
        return *this;
    }

    OPTIONAL_CPP20_CONSTEXPR Optional &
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

    OPTIONAL_CPP20_CONSTEXPR Optional &
    operator=(Optional &&Other) noexcept(
        std::is_nothrow_move_constructible<Ty>::value &&
        std::is_nothrow_move_assignable<Ty>::value) {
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

    template <typename U = Ty,
              typename std::enable_if<
                  !std::is_same<typename detail::remove_cvref<U>::type,
                                Optional>::value &&
                      !std::is_same<typename detail::remove_cvref<U>::type,
                                    in_place_t>::value &&
                      std::is_constructible<Ty, U &&>::value &&
                      std::is_assignable<Ty &, U &&>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR Optional &operator=(U &&Value) {
        if (this->HasValue) {
            this->Value = std::forward<U>(Value);
        } else {
            construct(std::forward<U>(Value));
            this->HasValue = true;
        }
        return *this;
    }

    template <typename U,
              typename std::enable_if<
                  std::is_constructible<Ty, const U &>::value &&
                      std::is_assignable<Ty &, const U &>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR Optional &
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

    template <typename U,
              typename std::enable_if<
                  std::is_constructible<Ty, U &&>::value &&
                      std::is_assignable<Ty &, U &&>::value,
                  int>::type = 0>
    OPTIONAL_CPP20_CONSTEXPR Optional &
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
    OPTIONAL_CPP20_CONSTEXPR Ty &emplace(Args &&...Arguments) {
        reset();
        construct(std::forward<Args>(Arguments)...);
        this->HasValue = true;
        return this->Value;
    }

    template <typename U, typename... Args>
    OPTIONAL_CPP20_CONSTEXPR Ty &
    emplace(std::initializer_list<U> List, Args &&...Arguments) {
        reset();
        construct(List, std::forward<Args>(Arguments)...);
        this->HasValue = true;
        return this->Value;
    }

    OPTIONAL_CPP20_CONSTEXPR void reset() noexcept {
        if (this->HasValue) {
            this->Value.~Ty();
            this->HasValue = false;
        }
    }

    OPTIONAL_CPP20_CONSTEXPR void swap(Optional &Other) noexcept(
        std::is_nothrow_move_constructible<Ty>::value &&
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
    NODISCARD constexpr bool has_value() const noexcept { return this->HasValue; }
    constexpr explicit operator bool() const noexcept { return this->HasValue; }

    OPTIONAL_CONSTEXPR Ty *operator->() noexcept {
        return std::addressof(this->Value);
    }
    OPTIONAL_CONSTEXPR const Ty *operator->() const noexcept {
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

    OPTIONAL_CPP20_CONSTEXPR Ty &value() & {
        if (!this->HasValue)
            throw bad_optional_access();
        return this->Value;
    }
    OPTIONAL_CPP20_CONSTEXPR const Ty &value() const & {
        if (!this->HasValue)
            throw bad_optional_access();
        return this->Value;
    }
    OPTIONAL_CPP20_CONSTEXPR Ty &&value() && {
        if (!this->HasValue)
            throw bad_optional_access();
        return std::move(this->Value);
    }
    OPTIONAL_CPP20_CONSTEXPR const Ty &&value() const && {
        if (!this->HasValue)
            throw bad_optional_access();
        return std::move(this->Value);
    }

    template <typename U>
    OPTIONAL_CONSTEXPR Ty value_or(U &&Default) const & {
        return this->HasValue ? this->Value : static_cast<Ty>(std::forward<U>(Default));
    }
    template <typename U>
    OPTIONAL_CONSTEXPR Ty value_or(U &&Default) && {
        return this->HasValue ? std::move(this->Value)
                    : static_cast<Ty>(std::forward<U>(Default));
    }

    // ----------------------------------------------------------------------
    // C++23 单子操作(P0798R8)
    // ----------------------------------------------------------------------
    // transform: 已置值则对值应用 f 并包装结果, 否则返回空。
    template <typename F>
    OPTIONAL_CONSTEXPR auto transform(F &&Fn) &
        -> Optional<typename std::remove_cv<
            typename detail::invoke_result<F &(Ty &)>::type>::type> {
        using Result = Optional<typename std::remove_cv<
            typename detail::invoke_result<F &(Ty &)>::type>::type>;
        if (!this->HasValue)
            return nullopt;
        return Result(detail::invoke(std::forward<F>(Fn), this->Value));
    }

    template <typename F>
    OPTIONAL_CONSTEXPR auto transform(F &&Fn) const &
        -> Optional<typename std::remove_cv<
            typename detail::invoke_result<F &(const Ty &)>::type>::type> {
        using Result = Optional<typename std::remove_cv<
            typename detail::invoke_result<F &(const Ty &)>::type>::type>;
        if (!this->HasValue)
            return nullopt;
        return Result(detail::invoke(std::forward<F>(Fn), this->Value));
    }

    template <typename F>
    OPTIONAL_CONSTEXPR auto transform(F &&Fn) &&
        -> Optional<typename std::remove_cv<
            typename detail::invoke_result<F(Ty)>::type>::type> {
        using Result = Optional<typename std::remove_cv<
            typename detail::invoke_result<F(Ty)>::type>::type>;
        if (!this->HasValue)
            return nullopt;
        return Result(
            detail::invoke(std::forward<F>(Fn), std::move(this->Value)));
    }

    template <typename F>
    OPTIONAL_CONSTEXPR auto transform(F &&Fn) const &&
        -> Optional<typename std::remove_cv<
            typename detail::invoke_result<F(const Ty)>::type>::type> {
        using Result = Optional<typename std::remove_cv<
            typename detail::invoke_result<F(const Ty)>::type>::type>;
        if (!this->HasValue)
            return nullopt;
        return Result(
            detail::invoke(std::forward<F>(Fn), std::move(this->Value)));
    }

    // and_then: f 返回 Optional<U>; 已置值则直接返回 f 的结果, 否则返回空。
    template <typename F>
    OPTIONAL_CONSTEXPR auto and_then(F &&Fn) &
        -> typename detail::remove_cvref<
            typename detail::invoke_result<F &(Ty &)>::type>::type {
        if (!this->HasValue)
            return nullopt;
        return detail::invoke(std::forward<F>(Fn), this->Value);
    }

    template <typename F>
    OPTIONAL_CONSTEXPR auto and_then(F &&Fn) const &
        -> typename detail::remove_cvref<
            typename detail::invoke_result<F &(const Ty &)>::type>::type {
        if (!this->HasValue)
            return nullopt;
        return detail::invoke(std::forward<F>(Fn), this->Value);
    }

    template <typename F>
    OPTIONAL_CONSTEXPR auto and_then(F &&Fn) &&
        -> typename detail::remove_cvref<
            typename detail::invoke_result<F(Ty)>::type>::type {
        if (!this->HasValue)
            return nullopt;
        return detail::invoke(std::forward<F>(Fn), std::move(this->Value));
    }

    template <typename F>
    OPTIONAL_CONSTEXPR auto and_then(F &&Fn) const &&
        -> typename detail::remove_cvref<
            typename detail::invoke_result<F(const Ty)>::type>::type {
        if (!this->HasValue)
            return nullopt;
        return detail::invoke(std::forward<F>(Fn), std::move(this->Value));
    }

    // or_else: 已置值则返回 *this, 否则返回 f()(须返回 Optional<Ty>)。
    template <typename F>
    OPTIONAL_CONSTEXPR Optional<Ty> or_else(F &&Fn) const & {
        return this->HasValue ? *this : std::forward<F>(Fn)();
    }
    template <typename F>
    OPTIONAL_CONSTEXPR Optional<Ty> or_else(F &&Fn) && {
        return this->HasValue ? std::move(*this) : std::forward<F>(Fn)();
    }

private:
    // 原位构造 T(直接作用于存储 union 的地址, 语义同 C++20 std::construct_at)
    template <typename... Args>
    void construct(Args &&...Arguments) {
        ::new (static_cast<void *>(std::addressof(this->Value)))
            Ty(std::forward<Args>(Arguments)...);
    }
};

// ========================================================================== //
// 比较运算符(与 C++17/23 标准 [optional.relops] 一一对应)                      //
// ========================================================================== //
// ---- optional 与 optional ----
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_equal<Ty, Uy>::value, bool>::type
    operator==(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Lhs) == static_cast<bool>(Rhs) &&
           (!static_cast<bool>(Lhs) || *Lhs == *Rhs);
}

template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_equal<Ty, Uy>::value, bool>::type
    operator!=(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return !(Lhs == Rhs);
}

template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Ty, Uy>::value, bool>::type
    operator<(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) && (!static_cast<bool>(Lhs) || *Lhs < *Rhs);
}

template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Uy, Ty>::value, bool>::type
    operator>(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Lhs) && (!static_cast<bool>(Rhs) || *Rhs < *Lhs);
}

template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Uy, Ty>::value, bool>::type
    operator<=(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
    return !(Rhs < Lhs);
}

template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Ty, Uy>::value, bool>::type
    operator>=(const Optional<Ty> &Lhs, const Optional<Uy> &Rhs) {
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
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_equal<Ty, Uy>::value, bool>::type
    operator==(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return static_cast<bool>(Lhs) && *Lhs == Rhs;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_equal<Uy, Ty>::value, bool>::type
    operator==(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) && Lhs == *Rhs;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_equal<Ty, Uy>::value, bool>::type
    operator!=(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return !(Lhs == Rhs);
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_equal<Uy, Ty>::value, bool>::type
    operator!=(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return !(Lhs == Rhs);
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Ty, Uy>::value, bool>::type
    operator<(const Optional<Ty> &Lhs, const Uy &Rhs) {
    // 空 < 任何值(标准 [optional.comp_with_t]: !x 时为 true)
    return static_cast<bool>(Lhs) ? *Lhs < Rhs : true;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Ty, Uy>::value, bool>::type
    operator<(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) ? Lhs < *Rhs : false;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Uy, Ty>::value, bool>::type
    operator>(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return static_cast<bool>(Lhs) ? Rhs < *Lhs : false;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less<Uy, Ty>::value, bool>::type
    operator>(const Ty &Lhs, const Optional<Uy> &Rhs) {
    // 任何值 > 空(标准 [optional.comp_with_t]: !x 时为 true)
    return static_cast<bool>(Rhs) ? *Rhs < Lhs : true;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less_equal<Ty, Uy>::value, bool>::type
    operator<=(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return !static_cast<bool>(Lhs) || *Lhs <= Rhs;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_less_equal<Ty, Uy>::value, bool>::type
    operator<=(const Ty &Lhs, const Optional<Uy> &Rhs) {
    return static_cast<bool>(Rhs) ? Lhs <= *Rhs : false;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_greater_equal<Ty, Uy>::value, bool>::type
    operator>=(const Optional<Ty> &Lhs, const Uy &Rhs) {
    return !static_cast<bool>(Lhs) || *Lhs >= Rhs;
}
template <typename Ty, typename Uy>
OPTIONAL_CONSTEXPR
    typename std::enable_if<detail::has_greater_equal<Ty, Uy>::value, bool>::type
    operator>=(const Ty &Lhs, const Optional<Uy> &Rhs) {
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
OPTIONAL_CONSTEXPR Optional<typename std::decay<Ty>::type>
make_optional(Ty &&Value) {
    return Optional<typename std::decay<Ty>::type>(std::forward<Ty>(Value));
}

template <typename Ty, typename... Args>
OPTIONAL_CONSTEXPR Optional<Ty> make_optional(Args &&...Arguments) {
    return Optional<Ty>(in_place, std::forward<Args>(Arguments)...);
}

template <typename Ty, typename U, typename... Args>
OPTIONAL_CONSTEXPR Optional<Ty>
make_optional(std::initializer_list<U> List, Args &&...Arguments) {
    return Optional<Ty>(in_place, List, std::forward<Args>(Arguments)...);
}

// ---- 小写别名与推导指引(便于按 std::optional 的拼写直接使用) ----
template <typename Ty>
using optional = Optional<Ty>;

#if OPTIONAL_CPP_LEVEL >= 201703L
template <typename Ty>
Optional(Ty) -> Optional<Ty>;
#endif

} // namespace infra

// ========================================================================== //
// 兼容层别名(infra::compat)                                                   //
// ========================================================================== //
// 兼容设置: C++23 起直接使用标准库 std::optional(完整 C++23 语义/API);
// 其余语言级别使用 infra::Optional —— 基于 C++11 语法完整实现 C++23 标准 API
// 的等价类型。
// @notice 别名放在本文件末尾(而非 VersionCompatibility.hpp 末尾): 保证无论
//         先包含哪个头文件, infra::Optional 都在别名之前完成定义。
namespace infra {
namespace compat {

#if PICTOR_HAS_CPP23
using std::bad_optional_access;
using std::in_place;
using std::in_place_t;
using std::make_optional;
using std::nullopt;
using std::nullopt_t;

template <typename Ty>
using Optional = std::optional<Ty>;
#else
using infra::bad_optional_access;
using infra::in_place;
using infra::in_place_t;
using infra::make_optional;
using infra::nullopt;
using infra::nullopt_t;

template <typename Ty>
using Optional = infra::Optional<Ty>;
#endif

} // namespace compat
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
        noexcept(noexcept(std::hash<typename std::remove_const<Ty>::type>()(
            std::declval<const Ty &>()))) {
        return static_cast<bool>(Value)
                   ? std::hash<typename std::remove_const<Ty>::type>()(*Value)
                   : result_type(0);
    }
};

} // namespace std

#endif // INFRA_FUNCTIONS_OPTIONAL_HPP
