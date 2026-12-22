#pragma once
// ============================================================================
// IntrusivePtr.hpp — 头文件 only 的侵入式引用计数智能指针 (C++20)
// ============================================================================
//
// 独立实现: 未复制 Boost 源码, 但 API 与语义对齐 Boost.SmartPtr 的
// boost::intrusive_ptr (1.87), 特别是 ADL 计数协议 intrusive_ptr_add_ref /
// intrusive_ptr_release 与 Boost 完全一致, 双方计数器与指针类型可互操作,
// 因此不引入 Boost Software License 义务 (差异清单见本目录 README.md).
//
// 关键不变量:
//   1. IntrusivePtr<T> 只保存一个 T* 成员, sizeof(IntrusivePtr<T>) == sizeof(T*);
//      无分离式控制块、无额外堆分配;
//   2. 指针非空 <=> 本对象持有一份引用; 增/减计数一律通过非限定调用
//      (ADL) 访问用户提供的 intrusive_ptr_add_ref / intrusive_ptr_release,
//      二者必须为 noexcept (否则 std::terminate), 且 release 负责 delete;
//   3. 拷贝 +1, 移动 +0, 析构/reset -1; 赋值走 copy-and-swap, 因此自赋值与
//      reset(get()) 安全;
//   4. 本类型自身不加锁; 跨线程并发安全由计数实现保证 (intrusive_ref_counter
//      <Derived, true> 用 std::atomic, <Derived, false> 仅限单线程);
//   5. 不提供 weak_ptr; 循环引用会导致泄漏, 由使用方负责打破.

#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

namespace infra
{

/**
 * @brief 侵入式计数协议约束
 * @tparam T 被指向类型 (可为 const 限定)
 * @note 经非限定调用 (ADL) 检查 T 的关联命名空间中是否存在
 *       intrusive_ptr_add_ref(T*) 与 intrusive_ptr_release(T*);
 *       满足该 concept 的类型即可安全用于 IntrusivePtr<T>.
 *       类模板本身不做该约束 (对齐 Boost, 允许 T 为不完整类型),
 *       该 concept 供使用方自查/静态断言.
 */
template <typename T>
concept IntrusiveRefCounted = requires(T* Pointer)
{
    intrusive_ptr_add_ref(Pointer);
    intrusive_ptr_release(Pointer);
};

// 前置声明: intrusive_ref_counter 的 ADL 入口与其类定义互相引用.
template <typename Derived, bool ThreadSafe = true>
class intrusive_ref_counter;

template <typename Derived, bool ThreadSafe>
void intrusive_ptr_add_ref(intrusive_ref_counter<Derived, ThreadSafe> const* Pointer) noexcept;

template <typename Derived, bool ThreadSafe>
void intrusive_ptr_release(intrusive_ref_counter<Derived, ThreadSafe> const* Pointer) noexcept;

/**
 * @brief CRTP 侵入式引用计数基类
 * @tparam Derived 派生类 (CRTP 参数)
 * @tparam ThreadSafe true 用 std::atomic 计数 (默认, 跨线程共享安全);
 *                    false 用普通整数计数 (仅限单线程, 无原子开销)
 * @note 计数从 0 开始; 拷贝构造将计数重置为 0, 拷贝赋值不传播计数,
 *       因此对象被引用期间不应拷贝/移动对象本体.
 *       析构为 protected: 只允许经 intrusive_ptr_release 以
 *       delete static_cast<Derived const*>(...) 的形式销毁, 派生类析构
 *       必须从该自由函数可见 (通常为 public).
 *       派生类无需再写任何函数: ADL 经基类所在命名空间 (infra) 找到
 *       intrusive_ptr_add_ref / intrusive_ptr_release.
 *       与 boost::intrusive_ref_counter 协议一致, 可互操作.
 */
template <typename Derived, bool ThreadSafe>
class intrusive_ref_counter
{
    using CounterType = std::conditional_t<ThreadSafe, std::atomic<uint32_t>, uint32_t>;

    // mutable: 允许经 const 指针 (IntrusivePtr<Derived const>) 修改计数;
    // 实际对象本身并非 const, 仅智能指针类型带 const 限定.
    mutable CounterType RefCount = 0;

    friend void intrusive_ptr_add_ref<Derived, ThreadSafe>(intrusive_ref_counter const* Pointer) noexcept;
    friend void intrusive_ptr_release<Derived, ThreadSafe>(intrusive_ref_counter const* Pointer) noexcept;

public:
    constexpr intrusive_ref_counter() noexcept = default;

    // 拷贝构造将计数重置为 0: 新对象不继承旧对象的引用.
    constexpr intrusive_ref_counter(intrusive_ref_counter const&) noexcept : RefCount(0) {}

    // 拷贝赋值不传播计数.
    constexpr intrusive_ref_counter& operator=(intrusive_ref_counter const&) noexcept { return *this; }

    /**
     * @brief 查询当前引用计数
     * @return 当前引用数
     * @note 与 boost::intrusive_ref_counter::use_count 对齐 (保留 Boost 拼写);
     *       仅诊断用途: 并发环境下读取值与后续动作之间计数可能已变化.
     */
    [[nodiscard]] constexpr uint32_t use_count() const noexcept
    {
        if constexpr (ThreadSafe)
            return RefCount.load(std::memory_order_relaxed);
        else
            return RefCount;
    }

protected:
    constexpr ~intrusive_ref_counter() = default;
};

/**
 * @brief 计数协议入口: 引用计数 +1 (协议名与 Boost 完全一致, 不可改名)
 * @param Pointer 被计数对象基类指针 (非空)
 */
template <typename Derived, bool ThreadSafe>
void intrusive_ptr_add_ref(intrusive_ref_counter<Derived, ThreadSafe> const* Pointer) noexcept
{
    if constexpr (ThreadSafe)
        Pointer->RefCount.fetch_add(1, std::memory_order_relaxed);
    else
        ++Pointer->RefCount;
}

/**
 * @brief 计数协议入口: 引用计数 -1, 归零时销毁对象 (协议名与 Boost 完全一致)
 * @param Pointer 被计数对象基类指针 (非空)
 */
template <typename Derived, bool ThreadSafe>
void intrusive_ptr_release(intrusive_ref_counter<Derived, ThreadSafe> const* Pointer) noexcept
{
    bool const IsLastReference = [&]() noexcept {
        if constexpr (ThreadSafe)
            // fetch_sub 返回旧值: 旧值 == 1 即本引用是最后一个;
            // acq_rel 保证"计数归零"与"该线程此前对该对象的全部访问"正确排序.
            return Pointer->RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1;
        else
            return --Pointer->RefCount == 0;
    }();

    if (IsLastReference)
        delete static_cast<Derived const*>(Pointer);
}

// 大驼峰别名 (项目命名规范); 与上面的 Boost 风格原名完全等价.
template <typename Derived, bool ThreadSafe = true>
using IntrusiveRefCounter = intrusive_ref_counter<Derived, ThreadSafe>;

/**
 * @brief 侵入式引用计数智能指针 (对齐 boost::intrusive_ptr)
 * @tparam T 被指向类型, 可为 const 限定 (IntrusivePtr<Widget const>)
 * @note 只保存一个 T*; 引用计数经 ADL 调用 intrusive_ptr_add_ref /
 *       intrusive_ptr_release (必须 noexcept, release 负责 delete).
 *       同一 IntrusivePtr 对象不得被多线程同时修改; 不同对象共享同一
 *       被指向对象时, 并发安全由计数实现保证 (见 intrusive_ref_counter).
 */
template <typename T>
class IntrusivePtr
{
    template <typename U>
    friend class IntrusivePtr; // 转换构造/赋值需访问其他实例化的私有成员

    T* Pointer = nullptr; // 唯一数据成员: 保证 sizeof(IntrusivePtr<T>) == sizeof(T*)

public:
    using element_type = T;
    using pointer = T*;

    constexpr IntrusivePtr() noexcept = default;
    constexpr IntrusivePtr(std::nullptr_t) noexcept {}

    /**
     * @brief 从裸指针构造 (隐式, 对齐 Boost)
     * @param RawPointer 被管理指针; 可为空
     * @param AddRef true 为该指针增加一次引用 (默认);
     *               false 接管调用方持有的现有引用, 不增加
     */
    constexpr IntrusivePtr(T* RawPointer, bool AddRef = true) noexcept : Pointer(RawPointer)
    {
        if (Pointer != nullptr && AddRef)
            intrusive_ptr_add_ref(Pointer);
    }

    // 拷贝: 引用计数 +1.
    constexpr IntrusivePtr(IntrusivePtr const& Other) noexcept : Pointer(Other.Pointer)
    {
        if (Pointer != nullptr)
            intrusive_ptr_add_ref(Pointer);
    }

    // 移动: 引用计数不变, 源置空.
    constexpr IntrusivePtr(IntrusivePtr&& Other) noexcept : Pointer(Other.Pointer)
    {
        Other.Pointer = nullptr;
    }

    /**
     * @brief 兼容转换构造: intrusive_ptr<U> -> intrusive_ptr<T>
     * @tparam U 源被指向类型
     * @note 仅当 U* 可转换为 T* 时参与重载; 计数经 T* 的 ADL 完成
     *       (派生类须在其关联命名空间提供匹配的重载).
     */
    template <typename U>
        requires(!std::same_as<U, T> && std::convertible_to<U*, T*>)
    constexpr IntrusivePtr(IntrusivePtr<U> const& Other) noexcept : Pointer(Other.Pointer)
    {
        if (Pointer != nullptr)
            intrusive_ptr_add_ref(Pointer);
    }

    template <typename U>
        requires(!std::same_as<U, T> && std::convertible_to<U*, T*>)
    constexpr IntrusivePtr(IntrusivePtr<U>&& Other) noexcept : Pointer(Other.Pointer)
    {
        Other.Pointer = nullptr;
    }

    constexpr ~IntrusivePtr()
    {
        if (Pointer != nullptr)
            intrusive_ptr_release(Pointer);
    }

    // 赋值统一走 copy-and-swap: 先增后减, 自赋值与 reset(get()) 均安全;
    // 若 Other 与本对象持有同一指针, 临时对象先 +1 保证中途不释放.
    constexpr IntrusivePtr& operator=(IntrusivePtr const& Other) noexcept
    {
        IntrusivePtr(Other).swap(*this);
        return *this;
    }

    template <typename U>
        requires(!std::same_as<U, T> && std::convertible_to<U*, T*>)
    constexpr IntrusivePtr& operator=(IntrusivePtr<U> const& Other) noexcept
    {
        IntrusivePtr(Other).swap(*this);
        return *this;
    }

    constexpr IntrusivePtr& operator=(IntrusivePtr&& Other) noexcept
    {
        IntrusivePtr(std::move(Other)).swap(*this);
        return *this;
    }

    template <typename U>
        requires(!std::same_as<U, T> && std::convertible_to<U*, T*>)
    constexpr IntrusivePtr& operator=(IntrusivePtr<U>&& Other) noexcept
    {
        IntrusivePtr(std::move(Other)).swap(*this);
        return *this;
    }

    constexpr IntrusivePtr& operator=(T* RawPointer) noexcept
    {
        IntrusivePtr(RawPointer).swap(*this);
        return *this;
    }

    /**
     * @brief 释放当前引用 (若持有)
     */
    constexpr void reset() noexcept { IntrusivePtr().swap(*this); }

    /**
     * @brief 替换为新的裸指针
     * @param RawPointer 新指针; 可为空
     * @param AddRef true 为新指针增加一次引用 (默认);
     *               false 接管调用方持有的现有引用, 不增加
     * @note reset(get()) (默认 AddRef=true) 安全: 临时对象先 +1 再与旧引用
     *       相抵, 不会误释放. reset(get(), false) 会把本对象自身持有的那份
     *       引用当作"接管对象"交还给临时对象并释放, 属调用方契约错误.
     */
    constexpr void reset(T* RawPointer, bool AddRef = true) noexcept
    {
        IntrusivePtr(RawPointer, AddRef).swap(*this);
    }

    /**
     * @brief 交出裸指针并放弃所有权 (不改变引用计数, 对齐 Boost 1.80+)
     * @return 原持有的裸指针, 可为空
     */
    [[nodiscard]] constexpr T* detach() noexcept
    {
        return std::exchange(Pointer, static_cast<T*>(nullptr));
    }

    /**
     * @brief 取裸指针 (O(1))
     * @return 持有的裸指针, 可为空
     */
    [[nodiscard]] constexpr T* get() const noexcept { return Pointer; }

    // 空指针解引用为未定义行为 (与 Boost 一致, 不加分支零开销).
    constexpr T& operator*() const noexcept { return *Pointer; }
    constexpr T* operator->() const noexcept { return Pointer; }

    constexpr explicit operator bool() const noexcept { return Pointer != nullptr; }

    // 只交换裸指针, 不触碰引用计数.
    constexpr void swap(IntrusivePtr& Other) noexcept
    {
        T* const Temporary = Pointer;
        Pointer = Other.Pointer;
        Other.Pointer = Temporary;
    }
};

// ---------------------------------------------------------------------------
// 比较: 只比较裸指针地址 (与 Boost 一致). != / < / <= / > / >= 由 C++20 从
// == / <=> 合成.
// ---------------------------------------------------------------------------

template <typename T, typename U>
[[nodiscard]] constexpr bool operator==(IntrusivePtr<T> const& Left, IntrusivePtr<U> const& Right) noexcept
{
    return Left.get() == Right.get();
}

template <typename T, typename U>
[[nodiscard]] constexpr bool operator==(IntrusivePtr<T> const& Left, U* Right) noexcept
{
    return Left.get() == Right;
}

template <typename T, typename U>
[[nodiscard]] constexpr bool operator==(T* Left, IntrusivePtr<U> const& Right) noexcept
{
    return Left == Right.get();
}

template <typename T>
[[nodiscard]] constexpr bool operator==(IntrusivePtr<T> const& Left, std::nullptr_t) noexcept
{
    return Left.get() == nullptr;
}

template <typename T>
[[nodiscard]] constexpr bool operator==(std::nullptr_t, IntrusivePtr<T> const& Right) noexcept
{
    return Right.get() == nullptr;
}

template <typename T, typename U>
[[nodiscard]] constexpr auto operator<=>(IntrusivePtr<T> const& Left, IntrusivePtr<U> const& Right) noexcept
{
    return std::compare_three_way()(Left.get(), Right.get());
}

template <typename T, typename U>
[[nodiscard]] constexpr auto operator<=>(IntrusivePtr<T> const& Left, U* Right) noexcept
{
    return std::compare_three_way()(Left.get(), Right);
}

template <typename T, typename U>
[[nodiscard]] constexpr auto operator<=>(T* Left, IntrusivePtr<U> const& Right) noexcept
{
    return std::compare_three_way()(Left, Right.get());
}

template <typename T>
[[nodiscard]] constexpr auto operator<=>(IntrusivePtr<T> const& Left, std::nullptr_t) noexcept
{
    return std::compare_three_way()(Left.get(), static_cast<T*>(nullptr));
}

template <typename T>
[[nodiscard]] constexpr auto operator<=>(std::nullptr_t, IntrusivePtr<T> const& Right) noexcept
{
    return std::compare_three_way()(static_cast<T*>(nullptr), Right.get());
}

// 非成员 swap: 直接交换裸指针, 比经移动构造的 std::swap 少一次临时构造.
template <typename T>
constexpr void swap(IntrusivePtr<T>& Left, IntrusivePtr<T>& Right) noexcept
{
    Left.swap(Right);
}

// ---------------------------------------------------------------------------
// 指针转换 (对齐 Boost): 结果经转换构造 +1, 计数语义与普通拷贝一致.
// ---------------------------------------------------------------------------

/**
 * @brief static_cast 对应的侵入式指针转换
 * @tparam T 目标被指向类型
 * @tparam U 源被指向类型
 * @param Pointer 源指针
 * @return 转换后指针 (增加一次引用)
 */
template <typename T, typename U>
[[nodiscard]] IntrusivePtr<T> static_pointer_cast(IntrusivePtr<U> const& Pointer) noexcept
{
    return IntrusivePtr<T>(static_cast<T*>(Pointer.get()));
}

/**
 * @brief const_cast 对应的侵入式指针转换
 * @tparam T 目标被指向类型
 * @tparam U 源被指向类型
 * @param Pointer 源指针
 * @return 转换后指针 (增加一次引用)
 */
template <typename T, typename U>
[[nodiscard]] IntrusivePtr<T> const_pointer_cast(IntrusivePtr<U> const& Pointer) noexcept
{
    return IntrusivePtr<T>(const_cast<T*>(Pointer.get()));
}

/**
 * @brief dynamic_cast 对应的侵入式指针转换
 * @tparam T 目标被指向类型
 * @tparam U 源被指向类型 (须为多态类型)
 * @param Pointer 源指针
 * @return 转换后指针; 转换失败返回空指针 (不产生引用)
 */
template <typename T, typename U>
[[nodiscard]] IntrusivePtr<T> dynamic_pointer_cast(IntrusivePtr<U> const& Pointer) noexcept
{
    if (T* const Casted = dynamic_cast<T*>(Pointer.get()))
        return IntrusivePtr<T>(Casted);
    return IntrusivePtr<T>();
}

} // namespace infra

// std::hash: 哈希裸指针地址 (std::hash<T*> 自 C++17 为 constexpr).
template <typename T>
struct std::hash<infra::IntrusivePtr<T>>
{
    [[nodiscard]] constexpr size_t operator()(infra::IntrusivePtr<T> const& Pointer) const noexcept
    {
        return std::hash<T*>{}(Pointer.get());
    }
};
