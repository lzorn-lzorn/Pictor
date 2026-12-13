#pragma once
// ============================================================================
// Fiber.hpp — 有栈协程(纤程): 用户态协作式执行上下文
// ============================================================================
//
// 与 Task<T>(无栈协程)互补: 可在任意深度调用栈中挂起/恢复. 栈内嵌于对象,
// 适合池化; 对象应放在池/堆上.
//
// 后端: 直接复用 boost.context(vendor/context)的 fcontext 汇编移植层
//   (make_fcontext / jump_fcontext), 覆盖 boost 支持的全部平台(x86-64 SysV/
//   Win64、i386、AArch64/AAPCS、ARM、RISC-V、ppc、s390x、mips 等); 本文件
//   不包含任何 boost 头文件 —— 仅以 extern "C" 声明其符号, CMake 按平台
//   编译对应汇编源(见 CMakeLists.txt). Sanitizer 适配由 boost 汇编内置
//   (以 sanitizer 标志编译汇编源时生效), 本层不再重复.
//
// 契约:
//   * 同一纤程同一时刻只能被一个线程 resume; 上一次 resume 返回后才可再次进入;
//   * 挂起中(Suspended)的纤程不得销毁(栈上对象不会析构);
//   * 入口函数必须 noexcept(异常逃逸即 terminate).
//
// 协议(fcontext 语义):
//   * resume(): jump 入纤程; 返回时以返回值的 Context 更新挂起点;
//   * 纤程内 suspend(): jump 回最近一次记录的调用方上下文; 再次切入时
//     suspend 返回, 用户代码继续;
//   * 首次切入时入口函数经 transfer 记录调用方上下文, 终点跳回后不再切入.

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>

#if defined(_MSC_VER)
#   define FIBER_NOINLINE __declspec(noinline)
#else
#   define FIBER_NOINLINE __attribute__((noinline))
#endif

namespace infra::task::fiber {

// ============================ fcontext ABI(与 boost.context 一致) ============

extern "C" {
/** @brief 转移记录: 两指针布局, x64 下经 RAX:RDX 返回(与 transfer_t 兼容). */
struct FTransfer {
    void* Context;
    void* Data;
};

/** @brief 切入目标上下文(其挂起点返回本调用; 返回来源上下文与附带数据). */
FTransfer jump_fcontext(void* To, void* Data);

/** @brief 构造初始执行上下文(StackTop 为栈顶高地址, 首帧向低地址生长). */
void* make_fcontext(void* StackTop, size_t StackSize, void (*Fn)(FTransfer));
}

/** @brief 切入纤程上下文. */
inline FTransfer jump(void* To, void* Data) noexcept {
    return jump_fcontext(To, Data);
}

/** @brief 构造纤程初始上下文(入口 = Fn, 首次切入时经 transfer 携带调用方). */
inline void* makeContext(void* StackTop, size_t StackSize, void (*Fn)(FTransfer)) noexcept {
    return make_fcontext(StackTop, StackSize, Fn);
}

// 栈存储: 作为 Fiber 的第一个基类(地址低于控制块, 下溢先踩金丝雀而不毁控制块).
template <size_t StackSize>
struct StackStorage {
    alignas(16) std::byte Bytes[StackSize];
};

}  // namespace infra::task::fiber

namespace infra {

/**
 * @brief 纤程控制块(与栈大小无关).
 */
class FiberBase {
public:
    enum class EFiberState : uint8_t {
        Empty,      // 没有入口函数
        Ready,      // 已绑定入口, 尚未开始
        Running,
        Suspended,  // 执行中途调用了 suspend
        Done,       // 入口函数已返回
    };

    FiberBase(FiberBase const&)            = delete;
    FiberBase& operator=(FiberBase const&) = delete;

    /** @brief 切入纤程, 直到它 suspend 或结束才返回; 可在纤程内调用(嵌套). */
    void resume() noexcept {
        assert(CurrentState == EFiberState::Ready || CurrentState == EFiberState::Suspended);
        FiberBase* const Caller = current();
        setCurrent(this);
        CurrentState = EFiberState::Running;
        task::fiber::FTransfer const Transfer = task::fiber::jump(StackContext, nullptr);
        StackContext = Transfer.Context;   // 更新挂起点(下次切入目标)
        setCurrent(Caller);
    }

    /** @brief 只能在纤程内调用: 切回 resume 的调用方; 再次切入时返回并继续. */
    static void suspend() noexcept {
        FiberBase* const Self = current();
        assert(Self && Self->CurrentState == EFiberState::Running);
        Self->switchOut(EFiberState::Suspended);
    }

    /** @brief 当前线程正在执行的纤程; 不在纤程内则为 nullptr. */
    [[nodiscard]] FIBER_NOINLINE static FiberBase* current() noexcept { return GCurrentFiber; }

    [[nodiscard]] EFiberState getState() const noexcept { return CurrentState; }
    [[nodiscard]] bool isDone() const noexcept { return CurrentState == EFiberState::Done; }

protected:
    using Thunk = void (*)(void* Callable, bool Run) noexcept;   // run 后销毁, 或只销毁

    FiberBase() noexcept = default;
    virtual ~FiberBase() { clear(); }   // virtual: 供 TaskSystem::doRunFiber 的 dynamic_cast

    void bind(std::byte* Low, std::byte* Top, void* Callable, Thunk ThunkFn) noexcept {
        StackLow    = Low;
        StackBytes  = static_cast<size_t>(Top - Low);
        CallablePtr = Callable;
        EntryThunk  = ThunkFn;
        ::new (Low) uint64_t(FiberCanary);
        StackContext = task::fiber::makeContext(Top, StackBytes, &entry);
        CurrentState = EFiberState::Ready;
    }

    /** @brief 回到 Empty. Suspended 的纤程不能销毁(栈上对象不会析构). */
    void clear() noexcept {
        assert(CurrentState != EFiberState::Running && CurrentState != EFiberState::Suspended);
        if (CurrentState == EFiberState::Ready) EntryThunk(CallablePtr, false);
        CurrentState = EFiberState::Empty;
    }

private:
    static constexpr uint64_t FiberCanary = 0xF1BE'A5CA'FEC0'FFEEull;

    FIBER_NOINLINE static void setCurrent(FiberBase* Fiber) noexcept { GCurrentFiber = Fiber; }

    /**
     * @brief 初始入口(make_fcontext 首帧; 首次切入时 transfer 携带调用方上下文).
     */
    static void entry(task::fiber::FTransfer Transfer) noexcept {
        FiberBase* const Self = current();
        Self->CallerContext = Transfer.Context;
        Self->EntryThunk(Self->CallablePtr, true);   // noexcept: 异常逃逸即 terminate
        Self->switchOut(EFiberState::Done);
        std::abort();                                // Done 的纤程不会再被切入
    }

    /**
     * @brief 切出: 跳回调用方; 再次切入时从此处返回并继续(记录新调用方).
     */
    void switchOut(EFiberState Next) noexcept {
        if (*std::launder(reinterpret_cast<const uint64_t*>(StackLow)) != FiberCanary) {
            std::fputs("Fiber: stack overflow detected\n", stderr);
            std::abort();
        }
        CurrentState = Next;
        task::fiber::FTransfer const Transfer = task::fiber::jump(CallerContext, nullptr);
        CallerContext = Transfer.Context;   // 下一次挂起的调用方上下文
    }

    static inline thread_local FiberBase* GCurrentFiber = nullptr;

    void*        StackContext  = nullptr;   // 本纤程的 fcontext(挂起点)
    void*        CallerContext = nullptr;   // 最近一次 resume 调用方的 fcontext
    std::byte*   StackLow      = nullptr;
    size_t       StackBytes    = 0;
    void*        CallablePtr   = nullptr;   // 入口对象, 存放在纤程栈顶
    Thunk        EntryThunk    = nullptr;
    EFiberState  CurrentState  = EFiberState::Empty;
};

/**
 * @brief 栈内嵌纤程: sizeof(Fiber<N>) ≈ N, 应池化/堆分配, 不要放线程栈上.
 */
template <size_t StackSize>
class Fiber final : private task::fiber::StackStorage<StackSize>, public FiberBase {
    static_assert(StackSize >= 4096, "栈至少 4 KiB");
    static_assert(StackSize % 16 == 0, "栈大小必须是 16 的倍数");

public:
    static constexpr size_t StackSizeBytes = StackSize;

    Fiber() noexcept = default;

    template <class F>
        requires(!std::same_as<std::decay_t<F>, Fiber>) && std::invocable<std::decay_t<F>&>
    explicit Fiber(F&& Entry) {
        reset(std::forward<F>(Entry));
    }

    /** @brief 绑定新入口, 下一次 resume 从头执行. 要求 Empty / Ready / Done. */
    template <class F>
        requires std::invocable<std::decay_t<F>&>
    void reset(F&& Entry) {
        using Fn = std::decay_t<F>;
        static_assert(sizeof(Fn) <= StackSize / 4, "入口对象过大");
        static_assert(alignof(Fn) <= 64);
        clear();
        // 入口对象直接构造在栈顶, 其下才是纤程调用栈: 不需要额外分配.
        uintptr_t const Top      = reinterpret_cast<uintptr_t>(this->Bytes + StackSize);
        uintptr_t const At       = (Top - sizeof(Fn)) & ~(uintptr_t(alignof(Fn)) - 1);
        Fn* const       Callable = ::new (reinterpret_cast<void*>(At)) Fn(std::forward<F>(Entry));
        bind(this->Bytes, reinterpret_cast<std::byte*>(At & ~uintptr_t(15)), Callable,
             [](void* Ptr, bool Run) noexcept {
                 Fn* const FnPtr = static_cast<Fn*>(Ptr);
                 if (Run) (*FnPtr)();
                 FnPtr->~Fn();
             });
    }
};

} // namespace infra
