#pragma once
// Invoker.hpp — 类型擦除调用胶水(每个方法/构造/自由函数一个函数指针)。
//
// Invoker 只负责执行: 编译期按签名展开实参解包, 运行期从 ValueRef 取值、
// 按返回形态写结果槽(值移动 / 借用带锚 / 平凡拷贝)。参数预检与重载选择
// 由消费端按元数据完成, 不在此处; 转换失败抛 infra 异常。

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include <infra/common/Exception.hpp>
#include <infra/reflect/Entry.hpp>
#include <infra/reflect/Registry.hpp>
#include <infra/reflect/TypeMeta.hpp>
#include <infra/reflect/Value.hpp>

namespace infra {

/**
 * @brief 参数临时区: 值语义类参数的拷贝存放处(生命周期覆盖整个调用)
 */
class ScratchFrame {
public:
    /**
     * @brief 把实参拷贝进临时区并返回可写引用
     * @tparam Ty 类参数类型(须已注册且可拷贝)
     * @param Ref 实参视图(Data 指向与 Ty 匹配的对象)
     * @return 临时区内的拷贝引用
     */
    template <typename Ty>
    [[nodiscard]] Ty &copyOf(const ValueRef &Ref) {
        const TypeMeta *Meta = metaOf<Ty>();
        if (!Meta) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: value argument of unregistered type '{}'",
                                          impl::qualifiedNameOf<Ty>());
        }
        Boxes.emplace_back(ValueBox::copyFrom(Meta, Ref.Data));
        return *static_cast<Ty *>(Boxes.back().raw());
    }

    /**
     * @brief 清空全部临时(调用结束后由持有者执行)
     */
    void clear() {
        Boxes.clear();
    }

    [[nodiscard]] size_t size() const noexcept {
        return Boxes.size();
    }

private:
    std::deque<ValueBox> Boxes;   // deque: 元素引用稳定
};

/**
 * @brief 实参解包: 编译期按 A 的形态选分支, 运行期校验并取值
 * @tparam A 签名中的参数形态(T& / const T& / T&& / T* / 标量 / 类值)
 * @param Ref 实参视图
 * @param Scratch 临时区(类值参数拷贝存放)
 * @return 形态对应的调用实参
 * @note 引用形态要求 Ref.Type 与叶子类型一致(消费端转换时保证), 类值形态
 *       拷贝进临时区后以左值引用返回(调用点拷贝构造一次)
 */
template <typename A>
[[nodiscard]] decltype(auto) unpackArg(const ValueRef &Ref, ScratchFrame &Scratch) {
    if constexpr (std::is_reference_v<A>) {
        using P = std::remove_reference_t<A>;          // T 或 const T
        const TypeMeta *Expected = metaOf<std::remove_cv_t<A>>();
        if (Expected && Ref.Type != Expected) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: argument type mismatch (expected '{}')",
                                          Expected->Id.QualifiedName);
        }
        return *static_cast<P *>(Ref.Data);
    } else if constexpr (std::is_pointer_v<A>) {
        return static_cast<A>(Ref.Data);               // 允许 null
    } else if constexpr (std::is_arithmetic_v<A> || std::is_enum_v<A>) {
        return *static_cast<const A *>(Ref.Data);
    } else {
        return Scratch.copyOf<A>(Ref);
    }
}

namespace impl {

// ========================= Lambda 注册支撑(REFL_LAMBDA 条目) =========================

template <typename>
inline constexpr bool AlwaysFalse = false;

/**
 * @brief lambda 签名萃取: decltype(&L::operator()) 复用 FunctionTraits
 * @note 泛型 lambda(模板 operator())无单一签名 → static_assert 明确诊断
 */
template <typename L, typename = void>
struct LambdaSignature {
    static_assert(AlwaysFalse<L>,
                  "REFL_LAMBDA: 仅支持非泛型 lambda(operator() 不能是模板)");
};
template <typename L>
struct LambdaSignature<L, std::void_t<decltype(&L::operator())>> {
    using Pointer = decltype(&L::operator());
    using Traits = FunctionTraits<Pointer>;
};

/**
 * @brief lambda 静态权威拷贝存储
 * @note 每个 lambda 表达式有唯一闭包类型 → 每份捕获状态互不串扰;
 *       注册期(静态初始化, 单线程)由 makeLambda 触发 ensure 拷贝构造;
 *       调用期只读 Value, 无锁安全; 析构函数不运行(程序期注册型调用约定)
 */
template <typename L>
struct LambdaReg {
    static inline std::optional<L> Box;
    static inline L *Value = nullptr;
    static L *ensure(const L &Lambda) {
        if (Value == nullptr) {
            Box.emplace(Lambda);
            Value = &*Box;
        }
        return Value;
    }
};

// 返回形态 → 结果槽写入(Invoker 公共部分)
template <typename R, typename Callable>
void writeResult(Callable &&Call, CallFrame &Frame) {
    if constexpr (std::is_void_v<R>) {
        std::forward<Callable>(Call)();
        if (Frame.Result) {
            Frame.Result->reset();
        }
    } else if constexpr (std::is_lvalue_reference_v<R>) {
        using RefTarget = std::remove_reference_t<R>;   // 可能带 const (如 const std::string&)
        using Plain     = std::remove_cv_t<RefTarget>;  // 注册表键用无 cv 类型
        auto &Value = std::forward<Callable>(Call)();
        if (!Frame.Result) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: missing result slot for borrow return");
        }
        Frame.Result->assignBorrow(metaOf<Plain>(),
                                   const_cast<Plain *>(std::addressof(Value)),
                                   std::is_const_v<RefTarget>,
                                   Frame.SelfAnchor);
    } else if constexpr (std::is_pointer_v<R>) {
        R Value = std::forward<Callable>(Call)();
        if (!Frame.Result) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: missing result slot for pointer return");
        }
        Frame.Result->assignBorrow(metaOf<std::remove_pointer_t<R>>(),
                                   static_cast<void *>(Value),
                                   false,
                                   Frame.SelfAnchor);
    } else if constexpr (std::is_scalar_v<R> || std::is_enum_v<R>) {
        R Value = std::forward<Callable>(Call)();
        if (!Frame.Result) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: missing result slot for value return");
        }
        Frame.Result->assignTrivial(std::addressof(Value), sizeof(R));
    } else {
        R Value = std::forward<Callable>(Call)();
        if (!Frame.Result) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: missing result slot for value return");
        }
        const TypeMeta *Meta = metaOf<R>();
        if (!Meta) {
            // 补丁③: 未注册的类值返回(如 std::string)装箱为独占所有权载荷,
            // 消费端按返回形状解释载荷(旧行为直接抛"unregistered type")
            auto *Heap = new R(std::move(Value));
            Frame.Result->reset();
            *Frame.Result = ValueBox::adopt(
                nullptr, EStorageKind::Unique, Heap,
                +[](void *P) { delete static_cast<R *>(P); });
            return;
        }
        Frame.Result->assignMove(Meta, std::addressof(Value));
    }
}

} // namespace impl

/**
 * @brief 成员方法 Invoker(静态成员指针亦经 traits 分派)
 * @tparam Ty 类类型
 * @tparam FnPtr 成员函数指针
 * @return Invoker 函数指针
 */
template <typename Ty, auto FnPtr>
[[nodiscard]] Invoker makeMethodInvoker() {
    using Traits = impl::FunctionTraits<std::remove_cv_t<decltype(FnPtr)>>;
    using Arguments = typename Traits::Arguments;
    return +[](CallFrame &Frame) {
        ScratchFrame &Scratch = *static_cast<ScratchFrame *>(Frame.Scratch);
        auto Call = [&]<size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            if constexpr (Traits::IsMemberFunction) {
                Ty *Self = static_cast<Ty *>(Frame.Self);
                return (Self->*FnPtr)(
                    unpackArg<std::tuple_element_t<I, Arguments>>(Frame.Args[I], Scratch)...);
            } else {
                return FnPtr(
                    unpackArg<std::tuple_element_t<I, Arguments>>(Frame.Args[I], Scratch)...);
            }
        };
        impl::writeResult<typename Traits::Return>(
            [&]() -> decltype(auto) {
                return Call(std::make_index_sequence<std::tuple_size_v<Arguments>>{});
            },
            Frame);
    };
}

/**
 * @brief 构造器 Invoker(Self 指向未构造内存)
 * @tparam Ty 类类型
 * @tparam A 参数类型
 * @return Invoker 函数指针
 */
template <typename Ty, typename... A>
[[nodiscard]] Invoker makeCtorInvoker() {
    return +[](CallFrame &Frame) {
        ScratchFrame &Scratch = *static_cast<ScratchFrame *>(Frame.Scratch);
        auto Call = [&]<size_t... I>(std::index_sequence<I...>) {
            std::construct_at(static_cast<Ty *>(Frame.Self),
                              unpackArg<A>(Frame.Args[I], Scratch)...);
        };
        Call(std::index_sequence_for<A...>{});
    };
}

/**
 * @brief Lambda Invoker(REFL_LAMBDA; 按类型回访 LambdaReg<L> 的静态拷贝)
 * @tparam L lambda 闭包类型
 * @note 调用经 LambdaReg<L>::Value 的静态存储拷贝 —— 无需函数指针/可寻址名字,
 *       捕获状态在注册期被拷贝进静态存储(mutable lambda 亦受支持)
 */
template <typename L>
[[nodiscard]] Invoker makeLambdaInvoker() {
    using Traits = typename impl::LambdaSignature<L>::Traits;
    using Arguments = typename Traits::Arguments;
    return +[](CallFrame &Frame) {
        ScratchFrame &Scratch = *static_cast<ScratchFrame *>(Frame.Scratch);
        auto Call = [&]<size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            return (*impl::LambdaReg<L>::Value)(
                unpackArg<std::tuple_element_t<I, Arguments>>(Frame.Args[I], Scratch)...);
        };
        impl::writeResult<typename Traits::Return>(
            [&]() -> decltype(auto) {
                return Call(std::make_index_sequence<std::tuple_size_v<Arguments>>{});
            },
            Frame);
    };
}

/**
 * @brief 自由函数 Invoker(Self 恒为 nullptr)
 * @tparam FnPtr 函数指针
 * @return Invoker 函数指针
 */
template <auto FnPtr>
[[nodiscard]] Invoker makeFreeFunctionInvoker() {
    using Traits = impl::FunctionTraits<std::remove_cv_t<decltype(FnPtr)>>;
    using Arguments = typename Traits::Arguments;
    return +[](CallFrame &Frame) {
        ScratchFrame &Scratch = *static_cast<ScratchFrame *>(Frame.Scratch);
        auto Call = [&]<size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            return FnPtr(unpackArg<std::tuple_element_t<I, Arguments>>(Frame.Args[I], Scratch)...);
        };
        impl::writeResult<typename Traits::Return>(
            [&]() -> decltype(auto) {
                return Call(std::make_index_sequence<std::tuple_size_v<Arguments>>{});
            },
            Frame);
    };
}

/**
 * @brief 字段访问器(编译期生成; 位域亦经成员指针语义正确读写)
 * @tparam Ty 类类型
 * @tparam FnPtr 成员对象指针
 * @return 访问器对
 * @note const 字段的 Set 保留(调用即抛, 给出可读诊断)
 */
template <typename Ty, auto FnPtr>
[[nodiscard]] FieldAccess makeFieldAccess() {
    using Field = std::remove_cvref_t<decltype(std::declval<Ty &>() .* FnPtr)>;
    constexpr bool IsConstField =
        std::is_const_v<std::remove_reference_t<decltype(std::declval<Ty &>() .* FnPtr)>>;
    FieldAccess Access;
    Access.Get = +[](const void *Self, ValueBox &Out) {
        const Field &Value = static_cast<const Ty *>(Self)->*FnPtr;
        Out.reset();
        if constexpr (std::is_scalar_v<Field> || std::is_enum_v<Field>) {
            Out.assignTrivial(std::addressof(Value), sizeof(Field));
        } else {
            Out = ValueBox::copyFrom(metaOf<Field>(), std::addressof(Value));
        }
    };
    Access.Set = +[](void *Self, const ValueRef &In) {
        if constexpr (IsConstField) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: cannot write const field");
        } else {
            static_cast<Ty *>(Self)->*FnPtr = *static_cast<const Field *>(In.Data);
        }
    };
    return Access;
}

/**
 * @brief 成员对象指针 → 字节偏移(标准做法; 位域无效, 虚基类不可用)
 */
template <typename Ty, auto FnPtr>
[[nodiscard]] size_t offsetOfMember() {
    return reinterpret_cast<size_t>(&(static_cast<Ty *>(nullptr)->*FnPtr));
}

/**
 * @brief 非虚基类子对象偏移(0x1 基址差; 虚基类不可用)
 */
template <typename Ty, typename Base>
[[nodiscard]] ptrdiff_t baseOffsetOf() {
    return reinterpret_cast<ptrdiff_t>(
               static_cast<Base *>(reinterpret_cast<Ty *>(0x1))) -
           1;
}

/**
 * @brief 虚基类上转型调整函数(编译期生成)
 */
template <typename Ty, typename Base>
[[nodiscard]] auto makeBaseAdjuster() -> void *(*)(void *) {
    return +[](void *Mem) -> void * {
        return static_cast<void *>(static_cast<Base *>(static_cast<Ty *>(Mem)));
    };
}

} // namespace infra
