#pragma once

// C++20，单头文件。MulticastDelegate 的订阅、广播和析构必须在同一所有者线程进行。
// ScopedConnection 和正在执行的广播都不能比事件活得更久；bindRaw/DelegateRef 不延长目标寿命。
// 正在析构或迁移的单播目标可以查询或 reset 原委托，但不能重绑或移走该委托（否则 terminate）。
// noexcept 多播只保证监听器不抛；按值参数的扇出复制若可能抛异常，broadcast 也允许抛出。
// Manual 压缩模式不延迟回调析构；维护阶段须主动 compact()，否则顺序表会持续保留旧项。
// reserveOrder 要计入尚未压缩的旧项；reserveSlots 要计入本轮广播尚未释放的槽位。

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace infra
{

inline constexpr std::size_t DefaultDelegateInlineSize = 32;

struct DelegateHandle
{
    std::uint64_t OwnerId = 0;
    std::uint32_t SlotIndex = 0;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return OwnerId != 0 && Generation != 0;
    }

    constexpr void reset() noexcept { *this = {}; }
    constexpr bool operator==(const DelegateHandle&) const noexcept = default;
};

struct DefaultDelegateAllocatePolicy
{
    [[nodiscard]] static void* allocate(std::size_t Size, std::size_t Alignment)
    {
        if (Alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
            return ::operator new(Size, std::align_val_t{Alignment});
        return ::operator new(Size);
    }

    static void deallocate(void* Memory, std::size_t, std::size_t Alignment) noexcept
    {
        if (Alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
            ::operator delete(Memory, std::align_val_t{Alignment});
        else
            ::operator delete(Memory);
    }
};

enum class DelegateCompaction { Automatic, Manual };

namespace details
{

inline std::uint64_t allocateDelegateOwnerId() noexcept
{
    static std::atomic<std::uint64_t> next{1};
    const auto id = next.fetch_add(1, std::memory_order_relaxed);
    if (id == 0) [[unlikely]] std::terminate();
    return id;
}

template <typename Policy>
void* allocateBytes(std::size_t size, std::size_t alignment)
{
    if (void* p = Policy::allocate(size, alignment)) return p;
    throw std::bad_alloc{};
}

// All instances of a policy are interchangeable; the policy must honor alignment
// and implement nonthrowing deallocate(pointer, original_size, original_alignment).
template <typename T, typename Policy>
struct PolicyAllocator
{
    using value_type = T;
    using is_always_equal = std::true_type;

    constexpr PolicyAllocator() noexcept = default;
    template <typename U>
    constexpr PolicyAllocator(const PolicyAllocator<U, Policy>&) noexcept {}

    [[nodiscard]] T* allocate(std::size_t n)
    {
        if (n > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            throw std::bad_array_new_length{};
        return static_cast<T*>(allocateBytes<Policy>(n * sizeof(T), alignof(T)));
    }

    void deallocate(T* p, std::size_t n) noexcept
    {
        Policy::deallocate(p, n * sizeof(T), alignof(T));
    }

    template <typename U>
    constexpr bool operator==(const PolicyAllocator<U, Policy>&) const noexcept { return true; }
};

template <std::size_t Size>
struct InlineStorage { alignas(std::max_align_t) std::byte Data[Size]; };
template <>
struct InlineStorage<0> {};

template <typename T>
inline constexpr unsigned char DelegateTypeTag = 0;

template <typename T>
inline constexpr bool NullableCallable = std::is_pointer_v<T> || std::is_member_pointer_v<T>;

template <auto F>
consteval bool nonNullConstant()
{
    if constexpr (NullableCallable<decltype(F)>)
    {
        using T = decltype(F);
        return !std::is_same_v<std::integral_constant<T, F>, std::integral_constant<T, nullptr>>;
    }
    else return true;
}

template <typename R, bool N, typename F, typename... A>
consteval bool compatible()
{
    if constexpr (!std::is_invocable_r_v<R, F, A...>) return false;
    else if constexpr (N && !std::is_nothrow_invocable_r_v<R, F, A...>) return false;
    else if constexpr (std::is_reference_v<R>)
    {
        // C++20: accept direct reference bindings, not a value/proxy conversion
        // that might materialize a temporary inside the erased invocation thunk.
        using From = std::invoke_result_t<F, A...>;
        return std::is_reference_v<From> &&
            std::is_convertible_v<std::add_pointer_t<std::remove_reference_t<From>>,
                                  std::add_pointer_t<std::remove_reference_t<R>>>;
    }
    else return true;
}

template <typename R, typename F, typename... A>
R invokeAs(F&& f, A&&... args) noexcept(std::is_nothrow_invocable_r_v<R, F, A...>)
{
    if constexpr (std::is_void_v<R>)
        static_cast<void>(std::invoke(std::forward<F>(f), std::forward<A>(args)...));
    else
        return std::invoke(std::forward<F>(f), std::forward<A>(args)...);
}

template <bool N>
[[noreturn]] void emptyInvocation() noexcept(N)
{
    if constexpr (N) std::terminate();
    else throw std::bad_function_call{};
}

template <typename T>
constexpr void* eraseObject(T* p) noexcept
{
    return const_cast<void*>(static_cast<const volatile void*>(p));
}

template <typename R, bool N, typename... A>
using InvokerPointer = R(*)(void*, A&&...) noexcept(N);

template <typename R, bool N, bool Copyable, std::size_t Size, typename Policy, typename... A>
class DelegateStorage
{
    using Inv = InvokerPointer<R, N, A...>;
    struct Operations
    {
        Inv Invoke{};
        void (*Destroy)(void*) noexcept {};
        void* (*Move)(void*, void*) noexcept {};
        void* (*Copy)(void*, const void*) {};
        const void* Tag{};
    };

    template <typename F>
    static constexpr bool FitsInline = Size != 0 && sizeof(F) <= Size &&
        alignof(F) <= alignof(std::max_align_t) && std::is_nothrow_move_constructible_v<F>;

    template <typename C>
    static consteval bool accepts()
    {
        using F = std::decay_t<C>;
        return compatible<R, N, F&, A...>() && std::constructible_from<F, C&&> &&
               std::move_constructible<F> && (!Copyable || std::copy_constructible<F>);
    }

    template <auto M, typename T>
    static consteval bool acceptsMethod()
    {
        return std::is_member_function_pointer_v<decltype(M)> && nonNullConstant<M>() &&
               compatible<R, N, decltype(M), T*, A...>();
    }

    template <typename F, typename C>
    static F* construct(void* buffer, C&& value)
    {
        if constexpr (FitsInline<F>)
            return std::construct_at(static_cast<F*>(buffer), std::forward<C>(value));
        else
        {
            void* p = allocateBytes<Policy>(sizeof(F), alignof(F));
            try { return std::construct_at(static_cast<F*>(p), std::forward<C>(value)); }
            catch (...) { Policy::deallocate(p, sizeof(F), alignof(F)); throw; }
        }
    }

    template <typename F>
    static consteval Operations objectOperations()
    {
        Operations ops{};
        ops.Invoke = +[](void* p, A&&... args) noexcept(N) -> R {
            return invokeAs<R>(*static_cast<F*>(p), std::forward<A>(args)...);
        };
        ops.Destroy = +[](void* p) noexcept {
            std::destroy_at(static_cast<F*>(p));
            if constexpr (!FitsInline<F>) Policy::deallocate(p, sizeof(F), alignof(F));
        };
        ops.Move = +[](void* dst, void* src) noexcept -> void* {
            if constexpr (FitsInline<F>)
            {
                F* old = static_cast<F*>(src);
                F* fresh = std::construct_at(static_cast<F*>(dst), std::move(*old));
                std::destroy_at(old);
                return fresh;
            }
            else return src;
        };
        if constexpr (Copyable)
            ops.Copy = +[](void* dst, const void* src) -> void* {
                return construct<F>(dst, *static_cast<const F*>(src));
            };
        ops.Tag = &DelegateTypeTag<F>;
        return ops;
    }

    template <typename F>
    static inline constexpr Operations ObjectOps = objectOperations<F>();

    static constexpr Operations borrowedOperations(Inv invoke) noexcept
    {
        return {invoke, nullptr,
                +[](void*, void* src) noexcept -> void* { return src; },
                +[](void*, const void* src) -> void* { return const_cast<void*>(src); },
                nullptr};
    }

    template <auto F>
    static inline constexpr Operations StaticOps = borrowedOperations(
        +[](void*, A&&... args) noexcept(N) -> R {
            return invokeAs<R>(F, std::forward<A>(args)...);
        });

    template <auto M, typename T>
    static inline constexpr Operations RawOps = borrowedOperations(
        +[](void* p, A&&... args) noexcept(N) -> R {
            return invokeAs<R>(M, static_cast<T*>(p), std::forward<A>(args)...);
        });

    template <typename T, typename M>
    struct RuntimeMemberBinding
    {
        T* Object;
        M Method;
        R operator()(A&&... args) noexcept(N)
        {
            return invokeAs<R>(Method, Object, std::forward<A>(args)...);
        }
    };

#if defined(_MSC_VER)
    [[msvc::no_unique_address]]
#else
    [[no_unique_address]]
#endif
    InlineStorage<Size> Inline;
    void* Object = nullptr;
    const Operations* Ops = nullptr;
    Inv Invoker = nullptr;

    // No extra state word. A target's destructor may query/reset this object,
    // but must not install a new target into storage still being destroyed.
    static inline constexpr Operations Busy{};

    void requireWritable() const noexcept
    {
        if (Ops == &Busy) [[unlikely]] std::terminate();
    }
    void setState(void* p, const Operations* ops) noexcept
    {
        Object = p;
        Ops = ops;
        Invoker = ops ? ops->Invoke : nullptr;
    }
    void* inlineData() noexcept
    {
        if constexpr (Size != 0) return Inline.Data;
        else return nullptr;
    }

    template <typename C>
    void initialize(C&& value)
    {
        using F = std::decay_t<C>;
        if constexpr (NullableCallable<F>)
            if (!value) return;
        setState(construct<F>(inlineData(), std::forward<C>(value)), &ObjectOps<F>);
    }

    void moveFrom(DelegateStorage& other) noexcept
    {
        other.requireWritable();
        if (!other.bound()) return;
        const auto* ops = other.Ops;
        void* src = other.Object;
        other.setState(nullptr, &Busy);
        setState(nullptr, &Busy);
        void* p = ops->Move(inlineData(), src);
        other.setState(nullptr, nullptr);
        setState(p, ops);
    }

    R call(A&&... args) const noexcept(N)
    {
        if (!Invoker) [[unlikely]] emptyInvocation<N>();
        return Invoker(Object, std::forward<A>(args)...);
    }

public:
    DelegateStorage() noexcept = default;
    DelegateStorage(std::nullptr_t) noexcept {}

    template <typename C>
        requires (!std::same_as<std::remove_cvref_t<C>, DelegateStorage> && accepts<C>())
    explicit DelegateStorage(C&& value) { initialize(std::forward<C>(value)); }

    DelegateStorage(const DelegateStorage& other) requires Copyable
    {
        if (other.bound())
        {
            const auto* ops = other.Ops;
            setState(ops->Copy(inlineData(), other.Object), ops);
        }
    }
    DelegateStorage(const DelegateStorage&) requires (!Copyable) = delete;
    DelegateStorage(DelegateStorage&& other) noexcept { moveFrom(other); }
    ~DelegateStorage() { reset(); }

    DelegateStorage& operator=(const DelegateStorage& other) requires Copyable
    {
        if (this != std::addressof(other))
        {
            requireWritable();
            DelegateStorage replacement(other);
            reset();
            moveFrom(replacement);
        }
        return *this;
    }
    DelegateStorage& operator=(const DelegateStorage&) requires (!Copyable) = delete;
    DelegateStorage& operator=(DelegateStorage&& other) noexcept
    {
        if (this != std::addressof(other))
        {
            requireWritable();
            if (!bound()) moveFrom(other);
            else
            {
                // `other` can be a delegate owned by our current target.
                DelegateStorage incoming(std::move(other));
                reset();
                moveFrom(incoming);
            }
        }
        return *this;
    }
    DelegateStorage& operator=(std::nullptr_t) noexcept { reset(); return *this; }

    [[nodiscard]] bool bound() const noexcept { return Invoker != nullptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return bound(); }
    void reset() noexcept
    {
        if (!bound()) return;
        const auto* ops = Ops;
        void* p = Object;
        setState(nullptr, &Busy);
        if (ops->Destroy) ops->Destroy(p);
        setState(nullptr, nullptr);
    }

    R execute(A... args) const noexcept(N) { return call(std::forward<A>(args)...); }
    R operator()(A... args) const noexcept(N) { return call(std::forward<A>(args)...); }
    bool executeIfBound(A... args) const noexcept(N) requires std::is_void_v<R>
    {
        if (!Invoker) return false;
        Invoker(Object, std::forward<A>(args)...);
        return true;
    }

    template <typename C> requires (accepts<C>())
    void bind(C&& value)
    {
        requireWritable();
        DelegateStorage replacement;
        replacement.initialize(std::forward<C>(value));
        reset();
        moveFrom(replacement);
    }
    template <auto F> requires (nonNullConstant<F>() && compatible<R, N, decltype((F)), A...>())
    void bindStatic() noexcept
    {
        requireWritable();
        reset();
        setState(nullptr, &StaticOps<F>);
    }
    template <typename T, typename M>
        requires (std::is_member_function_pointer_v<M> && compatible<R, N, M, T*, A...>())
    void bindRaw(T* instance, M method)
    {
        if (!instance) throw std::invalid_argument("bindRaw: null instance");
        if (!method) { reset(); return; }
        bind(RuntimeMemberBinding<T, M>{instance, method});
    }
    template <auto M, typename T> requires (acceptsMethod<M, T>())
    void bindRaw(T* instance)
    {
        if (!instance) throw std::invalid_argument("bindRaw: null instance");
        bindRaw<M>(*instance);
    }
    template <auto M, typename T> requires (acceptsMethod<M, T>())
    void bindRaw(T& instance) noexcept
    {
        requireWritable();
        reset();
        setState(eraseObject(std::addressof(instance)), &RawOps<M, T>);
    }
    template <auto M, typename T> requires (acceptsMethod<M, T>())
    void bindShared(std::shared_ptr<T> instance)
    {
        if (!instance) throw std::invalid_argument("bindShared: null instance");
        bind([p = std::move(instance)](A&&... args) noexcept(N) -> R {
            return invokeAs<R>(M, p.get(), std::forward<A>(args)...);
        });
    }
    template <auto M, typename T> requires (std::is_void_v<R> && acceptsMethod<M, T>())
    void bindWeak(std::weak_ptr<T> instance)
    {
        bind([w = std::move(instance)](A&&... args) noexcept(N) {
            if (auto p = w.lock()) invokeAs<R>(M, p.get(), std::forward<A>(args)...);
        });
    }
    template <auto M, typename T, typename C>
        requires (!std::is_void_v<R> && acceptsMethod<M, T>() &&
                  compatible<R, N, std::decay_t<C>&, A...>() &&
                  std::constructible_from<std::decay_t<C>, C&&> &&
                  std::move_constructible<std::decay_t<C>> &&
                  (!Copyable || std::copy_constructible<std::decay_t<C>>))
    void bindWeakOr(std::weak_ptr<T> instance, C&& onExpired)
    {
        using F = std::decay_t<C>;
        if constexpr (NullableCallable<F>)
            if (!onExpired) throw std::invalid_argument("bindWeakOr: null fallback");
        bind([w = std::move(instance), f = F(std::forward<C>(onExpired))]
             (A&&... args) mutable noexcept(N) -> R {
            if (auto p = w.lock()) return invokeAs<R>(M, p.get(), std::forward<A>(args)...);
            return invokeAs<R>(f, std::forward<A>(args)...);
        });
    }

    template <typename T>
    [[nodiscard]] bool holdsTarget() const noexcept
    {
        return Ops && Ops->Tag == &DelegateTypeTag<std::remove_cv_t<T>>;
    }
    template <typename T>
    [[nodiscard]] T* getTarget() noexcept
    {
        return holdsTarget<T>() ? static_cast<T*>(Object) : nullptr;
    }
    template <typename T>
    [[nodiscard]] const T* getTarget() const noexcept
    {
        return holdsTarget<T>() ? static_cast<const T*>(Object) : nullptr;
    }
};

// Borrows the callable LVALUE, including a function/member-pointer variable.
// The lvalue must outlive the view; a borrowed pointer becoming null is observed.
template <typename R, bool N, typename... A>
class DelegateRefStorage
{
    struct Operations
    {
        InvokerPointer<R, N, A...> Invoke;
        bool (*Present)(const void*) noexcept;
        bool AlwaysPresent = true;
    };

    template <typename F>
    static consteval Operations objectOperations()
    {
        Operations ops{+[](void* p, A&&... args) noexcept(N) -> R {
            return invokeAs<R>(*static_cast<F*>(p), std::forward<A>(args)...);
        }, nullptr};
        if constexpr (NullableCallable<F>)
        {
            ops.AlwaysPresent = false;
            ops.Present = +[](const void* p) noexcept { return *static_cast<const F*>(p) != nullptr; };
        }
        return ops;
    }
    template <typename F>
    static inline constexpr Operations ObjectOps = objectOperations<F>();
    template <auto F>
    static inline constexpr Operations StaticOps{
        +[](void*, A&&... args) noexcept(N) -> R {
            return invokeAs<R>(F, std::forward<A>(args)...);
        }, nullptr};
    template <auto M, typename T>
    static inline constexpr Operations RawOps{
        +[](void* p, A&&... args) noexcept(N) -> R {
            return invokeAs<R>(M, static_cast<T*>(p), std::forward<A>(args)...);
        }, nullptr};

    static inline constexpr Operations EmptyOps{nullptr, +[](const void*) noexcept { return false; }, false};
    void* Object = nullptr;
    const Operations* Ops = &EmptyOps;
    constexpr DelegateRefStorage(void* p, const Operations* ops) noexcept : Object(p), Ops(ops) {}

    R call(A&&... args) const noexcept(N)
    {
        if (!bound()) [[unlikely]] emptyInvocation<N>();
        return Ops->Invoke(Object, std::forward<A>(args)...);
    }

public:
    constexpr DelegateRefStorage() noexcept = default;
    constexpr DelegateRefStorage(std::nullptr_t) noexcept {}
    template <typename C>
        requires (!std::same_as<std::remove_cvref_t<C>, DelegateRefStorage> &&
                  std::is_lvalue_reference_v<C&&> && std::is_object_v<std::remove_reference_t<C>> &&
                  compatible<R, N, C&, A...>())
    constexpr DelegateRefStorage(C&& value) noexcept
    {
        using F = std::remove_reference_t<C>;
        if constexpr (NullableCallable<F>)
            if (!value) return;
        Object = eraseObject(std::addressof(value));
        Ops = &ObjectOps<F>;
    }
    template <auto F> requires (nonNullConstant<F>() && compatible<R, N, decltype((F)), A...>())
    [[nodiscard]] static consteval DelegateRefStorage bindStatic() noexcept
    {
        return {nullptr, &StaticOps<F>};
    }
    template <auto M, typename T>
        requires (std::is_member_function_pointer_v<decltype(M)> && nonNullConstant<M>() &&
                  compatible<R, N, decltype(M), T*, A...>())
    [[nodiscard]] static constexpr DelegateRefStorage bindRaw(T& instance) noexcept
    {
        return {eraseObject(std::addressof(instance)), &RawOps<M, T>};
    }
    [[nodiscard]] constexpr bool bound() const noexcept
    {
        return Ops->AlwaysPresent || Ops->Present(Object);
    }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return bound(); }
    constexpr void reset() noexcept { Object = nullptr; Ops = &EmptyOps; }
    R execute(A... args) const noexcept(N) { return call(std::forward<A>(args)...); }
    R operator()(A... args) const noexcept(N) { return call(std::forward<A>(args)...); }
    bool executeIfBound(A... args) const noexcept(N) requires std::is_void_v<R>
    {
        if (!bound()) return false;
        Ops->Invoke(Object, std::forward<A>(args)...);
        return true;
    }
};

template <typename R, bool N, std::size_t Size, typename Policy, typename... A>
class MulticastDelegateStorage
{
public:
    using callback_type = DelegateStorage<R, N, false, Size, Policy, A...>;

private:
    static constexpr auto InvalidSlot = (std::numeric_limits<std::uint32_t>::max)();
    static constexpr bool Fanout = ((!std::is_rvalue_reference_v<A> &&
        (std::is_reference_v<A> || std::copy_constructible<A>)) && ...);
    static constexpr bool NothrowBroadcast = N &&
        ((std::is_reference_v<A> || std::is_nothrow_constructible_v<A, A&>) && ...);

    enum class State : std::uint8_t { Free, Active, Retired, Exhausted };
    struct Slot
    {
        callback_type Callback;
        std::uint32_t Generation = 1;
        std::uint32_t Next = InvalidSlot;
        State Status = State::Free;
    };
    struct OrderedSlot { std::uint32_t Index, Generation; };

    mutable std::deque<Slot, PolicyAllocator<Slot, Policy>> Slots;
    mutable std::vector<OrderedSlot, PolicyAllocator<OrderedSlot, Policy>> Order;
    const std::uint64_t OwnerId = allocateDelegateOwnerId();
    const DelegateCompaction Compaction;
    mutable std::uint32_t FreeHead = InvalidSlot, RetiredHead = InvalidSlot;
    mutable std::size_t ActiveCount = 0, Depth = 0, Tombstones = 0;
    mutable bool Draining = false;
    bool Closing = false;

    void requireOpen() const
    {
        if (Closing) throw std::logic_error("MulticastDelegate: owner is shutting down");
    }
    [[nodiscard]] bool isActive(OrderedSlot e) const noexcept
    {
        if (e.Index >= Slots.size()) return false;
        const Slot& s = Slots[e.Index];
        return s.Status == State::Active && s.Generation == e.Generation;
    }
    DelegateHandle makeHandle(OrderedSlot e) const noexcept
    {
        return {OwnerId, e.Index, e.Generation};
    }
    void freeSlot(std::uint32_t i) const noexcept
    {
        Slot& s = Slots[i];
        s.Status = State::Free;
        s.Next = FreeHead;
        FreeHead = i;
    }
    std::uint32_t acquireSlot()
    {
        if (FreeHead != InvalidSlot)
        {
            const auto i = FreeHead;
            FreeHead = Slots[i].Next;
            Slots[i].Next = InvalidSlot;
            return i;
        }
        if (Slots.size() >= InvalidSlot) throw std::length_error("MulticastDelegate: no more slots");
        Slots.emplace_back();
        return static_cast<std::uint32_t>(Slots.size() - 1);
    }
    void retire(std::uint32_t i) noexcept
    {
        Slot& s = Slots[i];
        s.Status = State::Retired;
        ++s.Generation; // Unsigned wrap to zero permanently exhausts this slot.
        s.Next = RetiredHead;
        RetiredHead = i;
        --ActiveCount;
        ++Tombstones;
    }
    void compactNow() const noexcept
    {
        std::erase_if(Order, [this](OrderedSlot e) { return !isActive(e); });
        Tombstones = 0;
    }
    void finalize() const noexcept
    {
        if (Depth || Draining) return;
        Draining = true;
        while (RetiredHead != InvalidSlot)
        {
            const auto i = RetiredHead;
            Slot& s = Slots[i];
            RetiredHead = s.Next;
            s.Next = InvalidSlot;
            s.Callback.reset(); // May retire more slots or broadcast again.
            if (s.Generation) freeSlot(i);
            else s.Status = State::Exhausted;
        }
        if (Compaction == DelegateCompaction::Automatic && Tombstones &&
            (!ActiveCount || (Tombstones >= 16 && Tombstones >= Order.size() - Tombstones)))
            compactNow();
        Draining = false;
    }
    struct BroadcastScope
    {
        const MulticastDelegateStorage& Owner;
        explicit BroadcastScope(const MulticastDelegateStorage& owner) noexcept : Owner(owner)
        {
            ++Owner.Depth;
        }
        ~BroadcastScope() noexcept { if (--Owner.Depth == 0) Owner.finalize(); }
        BroadcastScope(const BroadcastScope&) = delete;
        BroadcastScope& operator=(const BroadcastScope&) = delete;
    };
    template <typename F>
    void forEachActive(F&& visit) const
    {
        BroadcastScope scope(*this);
        const auto end = Order.size();
        for (std::size_t i = 0; i < end; ++i)
        {
            const auto e = Order[i]; // Never hold a vector reference across a callback.
            Slot& s = Slots[e.Index]; // Deque references survive append.
            if (s.Status == State::Active && s.Generation == e.Generation && !visit(e, s.Callback))
                break;
        }
    }
    void broadcastImpl(A&... args) const noexcept(NothrowBroadcast) requires (std::is_void_v<R> && Fanout)
    {
        forEachActive([&](OrderedSlot, callback_type& cb) {
            cb.execute(args...);
            return true;
        });
    }

public:
    // This connection borrows its owner; external connections must die first.
    class ScopedConnection
    {
        MulticastDelegateStorage* Owner = nullptr;
        DelegateHandle Handle{};
    public:
        ScopedConnection() noexcept = default;
        ScopedConnection(MulticastDelegateStorage& owner, DelegateHandle h) noexcept
            : Owner(std::addressof(owner)), Handle(h) {}
        ScopedConnection(const ScopedConnection&) = delete;
        ScopedConnection& operator=(const ScopedConnection&) = delete;
        ScopedConnection(ScopedConnection&& other) noexcept
            : Owner(std::exchange(other.Owner, nullptr)), Handle(std::exchange(other.Handle, {})) {}
        ScopedConnection& operator=(ScopedConnection&& other) noexcept
        {
            if (this != std::addressof(other))
            {
                disconnect();
                Owner = std::exchange(other.Owner, nullptr);
                Handle = std::exchange(other.Handle, {});
            }
            return *this;
        }
        ~ScopedConnection() { disconnect(); }
        bool disconnect() noexcept
        {
            auto* owner = std::exchange(Owner, nullptr);
            const auto h = std::exchange(Handle, {});
            return owner && owner->remove(h);
        }
        [[nodiscard]] bool connected() const noexcept { return Owner && Owner->contains(Handle); }
        [[nodiscard]] DelegateHandle handle() const noexcept { return Handle; }
        DelegateHandle release() noexcept { Owner = nullptr; return std::exchange(Handle, {}); }
    };

    MulticastDelegateStorage() : MulticastDelegateStorage(DelegateCompaction::Automatic) {}
    explicit MulticastDelegateStorage(DelegateCompaction mode) : Compaction(mode) {}
    MulticastDelegateStorage(const MulticastDelegateStorage&) = delete;
    MulticastDelegateStorage& operator=(const MulticastDelegateStorage&) = delete;
    MulticastDelegateStorage(MulticastDelegateStorage&&) = delete;
    MulticastDelegateStorage& operator=(MulticastDelegateStorage&&) = delete;
    ~MulticastDelegateStorage()
    {
        // The owner must outlive all operations on it, including nested broadcasts.
        if (Depth || Draining) std::terminate();
        Closing = true;
        clear(); // Destroy user captures while Order, Slots and bookkeeping still exist.
    }

    DelegateHandle add(callback_type callback)
    {
        requireOpen();
        if (!callback) throw std::invalid_argument("MulticastDelegate::add: empty callback");
        const auto i = acquireSlot();
        Slot& s = Slots[i];
        s.Callback = std::move(callback);
        const OrderedSlot e{i, s.Generation};
        try { Order.push_back(e); }
        catch (...) { s.Callback.reset(); freeSlot(i); throw; }
        s.Status = State::Active;
        ++ActiveCount;
        return makeHandle(e);
    }
    template <typename C> requires std::constructible_from<callback_type, C>
    DelegateHandle addCallable(C&& value) { return add(callback_type(std::forward<C>(value))); }
    template <typename C> requires std::constructible_from<callback_type, C>
    [[nodiscard]] ScopedConnection connect(C&& value)
    {
        return {*this, addCallable(std::forward<C>(value))};
    }
    template <auto F> requires requires(callback_type& c) { c.template bindStatic<F>(); }
    DelegateHandle addStatic()
    {
        callback_type c; c.template bindStatic<F>(); return add(std::move(c));
    }
    template <auto M, typename T> requires requires(callback_type& c, T* p) { c.template bindRaw<M>(p); }
    DelegateHandle addRaw(T* p)
    {
        callback_type c; c.template bindRaw<M>(p); return add(std::move(c));
    }
    template <auto M, typename T> requires requires(callback_type& c, T& p) { c.template bindRaw<M>(p); }
    DelegateHandle addRaw(T& p)
    {
        callback_type c; c.template bindRaw<M>(p); return add(std::move(c));
    }
    template <auto M, typename T> requires requires(callback_type& c, std::shared_ptr<T> p) {
        c.template bindShared<M>(std::move(p)); }
    DelegateHandle addShared(std::shared_ptr<T> p)
    {
        callback_type c; c.template bindShared<M>(std::move(p)); return add(std::move(c));
    }
    template <auto M, typename T> requires requires(callback_type& c, std::weak_ptr<T> p) {
        c.template bindWeak<M>(std::move(p)); }
    DelegateHandle addWeak(std::weak_ptr<T> p)
    {
        callback_type c; c.template bindWeak<M>(std::move(p)); return add(std::move(c));
    }
    template <auto M, typename T, typename C>
        requires requires(callback_type& c, std::weak_ptr<T> p, C&& f) {
            c.template bindWeakOr<M>(std::move(p), std::forward<C>(f)); }
    DelegateHandle addWeakOr(std::weak_ptr<T> p, C&& f)
    {
        callback_type c;
        c.template bindWeakOr<M>(std::move(p), std::forward<C>(f));
        return add(std::move(c));
    }

    [[nodiscard]] bool contains(DelegateHandle h) const noexcept
    {
        return !Closing && h.isValid() && h.OwnerId == OwnerId && isActive({h.SlotIndex, h.Generation});
    }
    bool remove(DelegateHandle h) noexcept
    {
        if (!contains(h)) return false;
        retire(h.SlotIndex);
        finalize();
        return true;
    }
    void clear() noexcept
    {
        for (auto e : Order) if (isActive(e)) retire(e.Index);
        finalize();
    }
    [[nodiscard]] bool bound() const noexcept { return ActiveCount != 0; }
    [[nodiscard]] bool empty() const noexcept { return ActiveCount == 0; }
    [[nodiscard]] std::size_t size() const noexcept { return ActiveCount; }
    void reserveOrder(std::size_t n) { requireOpen(); Order.reserve(n); }
    void reserveSlots(std::size_t n)
    {
        requireOpen();
        if (n > InvalidSlot) throw std::length_error("MulticastDelegate: too many slots");
        while (Slots.size() < n)
        {
            Slots.emplace_back();
            freeSlot(static_cast<std::uint32_t>(Slots.size() - 1));
        }
    }
    // Manual mode defers order compaction only, never callback destruction.
    // Returns false during broadcast/reclamation; call again at an idle point.
    bool compact() noexcept
    {
        if (Depth || Draining) return false;
        if (Tombstones) compactNow();
        return true;
    }

    void broadcast(A... args) const noexcept(NothrowBroadcast) requires (std::is_void_v<R> && Fanout)
    {
        broadcastImpl(args...);
    }
    bool executeIfBound(A... args) const noexcept(NothrowBroadcast) requires (std::is_void_v<R> && Fanout)
    {
        if (empty()) return false;
        broadcastImpl(args...);
        return true;
    }
    template <typename H>
        requires (std::is_void_v<R> && !N && Fanout &&
                  std::is_nothrow_invocable_v<H&, DelegateHandle, std::exception_ptr>)
    void broadcastGuarded(H&& onError, A... args) const
    {
        forEachActive([&](OrderedSlot e, callback_type& cb) {
            try { cb.execute(args...); }
            catch (...) { std::invoke(onError, makeHandle(e), std::current_exception()); }
            return true;
        });
    }
    template <typename V> requires (!std::is_void_v<R> && Fanout && std::invocable<V&, R>)
    void visitResults(V&& visitor, A... args) const
    {
        forEachActive([&](OrderedSlot, callback_type& cb) {
            if constexpr (std::convertible_to<std::invoke_result_t<V&, R>, bool>)
                return static_cast<bool>(std::invoke(visitor, cb.execute(args...)));
            else
            {
                std::invoke(visitor, cb.execute(args...));
                return true;
            }
        });
    }
    // The returned vector belongs to the caller and keeps its standard allocator.
    // Use visitResults() for allocation-free consumption or a caller-owned buffer.
    [[nodiscard]] auto collect(A... args) const
        requires (!std::is_void_v<R> && !std::is_reference_v<R> && std::move_constructible<R> && Fanout)
    {
        std::vector<std::remove_cv_t<R>> out;
        out.reserve(ActiveCount);
        forEachActive([&](OrderedSlot, callback_type& cb) {
            out.emplace_back(cb.execute(args...));
            return true;
        });
        return out;
    }
};

template <typename Signature> struct SignatureTypes;

template <typename R, bool N, typename... A>
struct DelegateTypes
{
    template <bool Copyable, std::size_t Size, typename Policy>
    using Single = DelegateStorage<R, N, Copyable, Size, Policy, A...>;
    using Ref = DelegateRefStorage<R, N, A...>;
    template <std::size_t Size, typename Policy>
    using Multi = MulticastDelegateStorage<R, N, Size, Policy, A...>;
};
template <typename R, typename... A>
struct SignatureTypes<R(A...)> : DelegateTypes<R, false, A...> {};
template <typename R, typename... A>
struct SignatureTypes<R(A...) noexcept> : DelegateTypes<R, true, A...> {};

} // namespace details

template <typename Signature, std::size_t InlineSize = DefaultDelegateInlineSize,
          typename AllocationPolicy = DefaultDelegateAllocatePolicy>
using Delegate = typename details::SignatureTypes<Signature>::template Single<true, InlineSize, AllocationPolicy>;

template <typename Signature, std::size_t InlineSize = DefaultDelegateInlineSize,
          typename AllocationPolicy = DefaultDelegateAllocatePolicy>
using UniqueDelegate = typename details::SignatureTypes<Signature>::template Single<false, InlineSize, AllocationPolicy>;

template <typename Signature>
using DelegateRef = typename details::SignatureTypes<Signature>::Ref;

// Single-owner-thread only. New subscriptions are visible to the next (possibly
// nested) broadcast, not the current one. A removed subscription is skipped
// immediately; its target stays alive until the outermost broadcast returns.
template <typename Signature, std::size_t InlineSize = DefaultDelegateInlineSize,
          typename AllocationPolicy = DefaultDelegateAllocatePolicy>
using MulticastDelegate = typename details::SignatureTypes<Signature>::template Multi<InlineSize, AllocationPolicy>;

template <typename Signature> using HeapDelegate = Delegate<Signature, 0>;
template <typename Signature> using HeapUniqueDelegate = UniqueDelegate<Signature, 0>;

} // namespace infra
