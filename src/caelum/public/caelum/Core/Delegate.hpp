// Delegate.hpp — 轻量多播委托(引擎无关版, 语义对齐参考实现 UniqueDelegate 与
// 设计文档 §5.1 L3 控件信号).
//
// 特点:
//   * 订阅返回 DelegateHandle, 可按句柄取消;
//   * subscribe 只追加、不复用槽位索引 → 句柄无 ABA;
//   * broadcast 不触发分配、跳过死槽; 析构/移动语义完整;
//   * Subscription 为 RAII 自动退订包装(控件析构自动断开).
//
// 线程模型: 订阅/广播/析构必须在同一线程(与 UI 数据禁锢一致, §15.3).

#pragma once

#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace caelum {

struct DelegateHandle
{
    std::uint64_t Raw{0};

    [[nodiscard]] bool Valid() const noexcept { return Raw != 0; }
    void Reset() noexcept { Raw = 0; }
    friend bool operator==(DelegateHandle A, DelegateHandle B) noexcept { return A.Raw == B.Raw; }
    friend bool operator!=(DelegateHandle A, DelegateHandle B) noexcept { return A.Raw != B.Raw; }
};

template<class Signature>
class Delegate;

// 可调用对象持有器(泛型订阅: 捕获 lambda / 仿函数; 订阅时堆分配一次, 冷路径).
template<class T, class R, class... Args>
struct CallableHolder
{
    T Fn;

    explicit CallableHolder(T&& F) : Fn(std::move(F)) {}

    static R Invoke(void* Context, Args... A)
    {
        return static_cast<CallableHolder*>(Context)->Fn(A...);
    }

    static void Destroy(void* Context)
    {
        delete static_cast<CallableHolder*>(Context);
    }
};

template<class R, class... Args>
class Delegate<R(Args...)>
{
public:
    using FunctionType = R (*)(void*, Args...);
    using DestroyType = void (*)(void*);

    Delegate() = default;
    Delegate(Delegate const&) = delete;
    Delegate& operator=(Delegate const&) = delete;

    Delegate(Delegate&& Other) noexcept
        : Slots(std::move(Other.Slots)),
          LiveCount(Other.LiveCount),
          NextGeneration(Other.NextGeneration)
    {
        // std::vector 移动后源容器为空(标准库实现一致行为): 槽位与持有器所有权
        // 全部转移, 源委托析构不再触碰.
        Other.LiveCount = 0;
        Other.NextGeneration = 1;
    }

    Delegate& operator=(Delegate&& Other) noexcept
    {
        if (this != &Other)
        {
            DestroyAllSlots();
            Slots = std::move(Other.Slots);
            LiveCount = Other.LiveCount;
            NextGeneration = Other.NextGeneration;
            Other.LiveCount = 0;
            Other.NextGeneration = 1;
        }
        return *this;
    }

    ~Delegate()
    {
        DestroyAllSlots();
    }

    // 订阅自由函数/静态函数.
    DelegateHandle Subscribe(R (*Free)(Args...))
    {
        return SubscribeRaw(reinterpret_cast<FunctionType>(Free), nullptr, nullptr);
    }

    // 订阅成员函数.
    template<class T, R (T::*Method)(Args...)>
    DelegateHandle Subscribe(T* Object)
    {
        return SubscribeRaw(
            [](void* Ctx, Args... A) -> R { return (static_cast<T*>(Ctx)->*Method)(A...); }, Object,
            nullptr);
    }

    template<class T, R (T::*Method)(Args...) const>
    DelegateHandle Subscribe(T const* Object)
    {
        return SubscribeRaw(
            [](void* Ctx, Args... A) -> R { return (static_cast<T const*>(Ctx)->*Method)(A...); },
            const_cast<void*>(static_cast<void const*>(Object)), nullptr);
    }

    // 订阅任意可调用对象(捕获 lambda/仿函数): 持有器堆分配, 随退订/析构释放.
    template<class Callable>
    DelegateHandle Subscribe(Callable&& F)
    {
        using Holder = CallableHolder<std::decay_t<Callable>, R, Args...>;
        auto* HolderPtr = new Holder(std::forward<Callable>(F));
        return SubscribeRaw(&Holder::Invoke, HolderPtr, &Holder::Destroy);
    }

    void Unsubscribe(DelegateHandle Handle) noexcept
    {
        if (!Handle.Valid())
        {
            return;
        }
        for (Slot& S : Slots)
        {
            if (S.Handle == Handle)
            {
                if (S.Destroy)
                {
                    S.Destroy(S.Context);
                }
                S.Alive = false;
                S.Context = nullptr;
                S.Destroy = nullptr;
                --LiveCount;
                return;
            }
        }
    }

    // 广播: 跳过死槽; 不修改订阅集合(broadcast 可重入).
    void Broadcast(Args... A) const
    {
        for (Slot const& S : Slots)
        {
            if (S.Alive)
            {
                S.Fn(S.Context, A...);
            }
        }
    }

    void operator()(Args... A) const { Broadcast(A...); }

    void Clear() noexcept
    {
        DestroyAllSlots();
        Slots.clear();
        LiveCount = 0;
    }

    [[nodiscard]] bool Empty() const noexcept { return LiveCount == 0; }
    [[nodiscard]] std::size_t Size() const noexcept { return LiveCount; }

private:
    struct Slot
    {
        FunctionType Fn{nullptr};
        void* Context{nullptr};
        DestroyType Destroy{nullptr};
        DelegateHandle Handle{};
        bool Alive{false};
    };

    void DestroyAllSlots() noexcept
    {
        for (Slot& S : Slots)
        {
            if (S.Destroy)
            {
                S.Destroy(S.Context);
                S.Context = nullptr;
                S.Destroy = nullptr;
            }
        }
    }

    DelegateHandle SubscribeRaw(FunctionType Fn, void* Context, DestroyType Destroy)
    {
        const std::uint64_t Index = static_cast<std::uint64_t>(Slots.size()) + 1;
        const std::uint64_t Gen = static_cast<std::uint64_t>(NextGeneration++);
        DelegateHandle Handle{ (Gen << 32) | Index };
        Slots.push_back(Slot{Fn, Context, Destroy, Handle, true});
        ++LiveCount;
        return Handle;
    }

    mutable std::vector<Slot> Slots;
    std::size_t LiveCount{0};
    std::uint32_t NextGeneration{1};
};

// RAII 自动退订(绑定/信号订阅随控件析构断开, §10.2).
template<class Signature>
class Subscription
{
public:
    Subscription() = default;

    Subscription(Delegate<Signature>& Owner, DelegateHandle Handle)
        : Owner_(&Owner), Handle_(Handle)
    {
    }

    Subscription(Subscription const&) = delete;
    Subscription& operator=(Subscription const&) = delete;

    Subscription(Subscription&& Other) noexcept
        : Owner_(Other.Owner_), Handle_(Other.Handle_)
    {
        Other.Owner_ = nullptr;
        Other.Handle_.Reset();
    }

    Subscription& operator=(Subscription&& Other) noexcept
    {
        if (this != &Other)
        {
            Reset();
            Owner_ = Other.Owner_;
            Handle_ = Other.Handle_;
            Other.Owner_ = nullptr;
            Other.Handle_.Reset();
        }
        return *this;
    }

    ~Subscription() { Reset(); }

    void Reset() noexcept
    {
        if (Owner_ && Handle_.Valid())
        {
            Owner_->Unsubscribe(Handle_);
        }
        Owner_ = nullptr;
        Handle_.Reset();
    }

    [[nodiscard]] bool Valid() const noexcept { return Owner_ != nullptr && Handle_.Valid(); }

private:
    Delegate<Signature>* Owner_{nullptr};
    DelegateHandle Handle_{};
};

} // namespace caelum
