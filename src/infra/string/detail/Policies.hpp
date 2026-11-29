//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_POLICIES_HPP
#define PICTOR_INFRA_POLICIES_HPP

/**
 * @file Policies.hpp
 * @brief BasicString 的策略标签与存储元信息(COW / SSO 策略、三态模式、控制块)。
 *
 * 设计不变量(详见 BasicString.hpp 文件头):
 * - 对象布局与 CowPolicy / SsoPolicy 无关, 策略只是编译期行为差异;
 * - COW 引用计数放在堆控制块中, 绝不进入对象布局与 SSO 路径;
 * - 任何策略组合下对象都可平凡重定位(memcpy 搬迁), 因为对象内不存自指针。
 */

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include <infra/common/VersionCompatibility.hpp>

namespace infra{
// ---------------------------------------------------------------------------
// 策略标签
// ---------------------------------------------------------------------------

/** @brief 唯一所有权策略: 拷贝即深拷贝(与 C++11 后 std::string 语义一致), 默认策略 */
struct UniqueOwnership {
};

/** @brief 线程安全引用计数: CopyOnWrite 的默认计数模式 */
struct ThreadSafeRefCount {
};

/** @brief 单线程引用计数: 仅当 COW 字符串保证不跨线程共享时使用 */
struct SingleThreadedRefCount {
};

/**
 * @brief 写时复制策略: 拷贝构造共享堆块, 首次非 const 访问前分离(detach)
 * @tparam RefCountMode 引用计数模式: ThreadSafeRefCount / SingleThreadedRefCount
 * @note 短字符串(SSO)不参与共享; 引用计数只对堆模式生效
 */
template<typename RefCountMode>
struct CopyOnWrite {
    static_assert(std::is_same<RefCountMode, ThreadSafeRefCount>::value ||
                  std::is_same<RefCountMode, SingleThreadedRefCount>::value,
                  "CopyOnWrite: 引用计数模式必须是 ThreadSafeRefCount 或 SingleThreadedRefCount");
};

/** @brief 启用 SSO: 短字符串内联于对象(char 21 / char16_t 10 / char32_t 4 单元), 默认策略 */
struct EnableSso {
};

/** @brief 关闭 SSO: 内容恒在堆上, 移动后 data() 地址不变(先发视图再移动不悬垂) */
struct DisableSso {
};

/**
 * @brief 可平凡重定位判定: 容器可用它对元素做 memcpy 搬迁(见 BasicString 特化)
 * @tparam T 被搬迁的元素类型
 */
template<typename T>
struct IsTriviallyRelocatable : std::is_trivially_copyable<T> {
};

template<typename CharType, typename CowPolicy, typename SsoPolicy>
class BasicString;

namespace string_detail{
// ---------------------------------------------------------------------------
// 策略判定
// ---------------------------------------------------------------------------

template<typename CowPolicy>
struct IsCowPolicy : std::false_type {
};

template<typename RefCountMode>
struct IsCowPolicy<CopyOnWrite<RefCountMode> > : std::true_type {
};

template<typename RefCountMode>
struct IsThreadSafeRefCount : std::false_type {
};

template<>
struct IsThreadSafeRefCount<ThreadSafeRefCount> : std::true_type {
};

template<typename SsoPolicy>
struct IsSsoEnabled : std::true_type {
};

template<>
struct IsSsoEnabled<DisableSso> : std::false_type {
};

// ---------------------------------------------------------------------------
// 支持的字符类型
// ---------------------------------------------------------------------------

template<typename CharType>
struct IsSupportedCharType : std::false_type {
};

template<>
struct IsSupportedCharType<char> : std::true_type {
};

template<>
struct IsSupportedCharType<char16_t> : std::true_type {
};

template<>
struct IsSupportedCharType<char32_t> : std::true_type {
};

// ---------------------------------------------------------------------------
// SSO 容量: 24 字节联合 = 内容 K 单元 + 空终止 1 单元 + 长度字节 + 标志字节
//   K * S + S + 2 <= 24  →  K = 22 / S - 1
//   char: 21 / char16_t: 10 / char32_t: 4; DisableSso: 0(仅空串内联)
// ---------------------------------------------------------------------------

template<typename CharType, bool SsoEnabled>
struct SsoCapacityOf;

template<typename CharType>
struct SsoCapacityOf<CharType, true> {
    static const std::size_t Value = 22u / sizeof(CharType) - 1u;
};

template<typename CharType>
struct SsoCapacityOf<CharType, false> {
    static const std::size_t Value = 0u;
};

// 按 C++11 规则给出类外定义(被 odr-use 时需要)
template<typename CharType>
const std::size_t SsoCapacityOf<CharType, true>::Value;
template<typename CharType>
const std::size_t SsoCapacityOf<CharType, false>::Value;

// 堆容量上限: 末字节判别位复用 cap 最高字节(小端) → cap <= 2^56 - 1
constexpr std::size_t MaxHeapCapacity = (std::size_t(1) << 56) - 1;

// ---------------------------------------------------------------------------
// 三态模式(末字节判别: 见 BasicString.hpp 布局说明)
// ---------------------------------------------------------------------------

enum class EStringMode : std::uint8_t {
    UniqueHeap = 0, // 独占堆: 末字节 = cap 最高字节(恒 0)
    SSO        = 1, // 内联:   末字节 = 显式标志 1
    COWHeap    = 2  // 共享堆: 末字节 = 控制块指针最低字节(控制块 64 对齐)
};

// ---------------------------------------------------------------------------
// 24 字节三态联合(小端; 末字节为判别位)
// 注: SSO 标志不再作为 SSO 结构成员 —— char32_t 下 SSO 结构天然不足 24 字节,
//     判别位统一读写联合的固定末字节(字节 23, 见 BasicString 的 getModeOf/setModeByte)。
// ---------------------------------------------------------------------------

template<typename CharType, std::size_t SSOCapacity>
union StringStorage {
    struct SsoRep {
        CharType Buffer[SSOCapacity + 1]; // 恒空终止
        std::uint8_t Length;              // 0..SSOCapacity
        // 判别位(恒 1)位于联合末字节, 不在本结构内
    } Sso;

    struct UniqueRep {
        CharType *Data;
        std::size_t Size;
        std::size_t Capacity; // <= 2^56 - 1 → 末字节(最高字节)恒 0
    } Unique;

    struct CowRep {
        CharType *Data;
        std::size_t Size;
        std::uintptr_t Control; // 控制块指针, 高字节承载 tag 2(末字节 = 指针最高字节)
    } Cow;
};

// ---------------------------------------------------------------------------
// COW 控制块: 置于堆块偏移 0 处(随堆块 64 对齐, 缓存行友好);
// 对象内存储的"控制块指针 | tag"把 tag 放在高字节(第 56..63 位),
// 用户空间指针高字节恒 0 → 与 cap 高字节(=0)/SSO 判别字节共用末字节判别位
// ---------------------------------------------------------------------------

template<typename RefCountMode>
struct CowControl;

template<>
struct CowControl<ThreadSafeRefCount> {
    std::atomic<std::uint32_t> RefCount;
    std::size_t Capacity;

    explicit CowControl(std::size_t InCap) : RefCount(1),
                                             Capacity(InCap) {
    }
};

template<>
struct CowControl<SingleThreadedRefCount> {
    std::uint32_t RefCount;
    std::size_t Capacity;

    explicit CowControl(std::size_t InCap) : RefCount(1),
                                             Capacity(InCap) {
    }
};

// 策略 → 控制块类型; 唯一所有权策略无控制块(void)
template<typename CowPolicy>
struct CowControlTypeOf {
    using type = void;
};

template<typename RefCountMode>
struct CowControlTypeOf<CopyOnWrite<RefCountMode> > {
    using type = CowControl<RefCountMode>;
};

// 策略 → 引用计数模式; 唯一所有权策略取占位(其 COW 代码路径从不实例化)
template<typename CowPolicy>
struct RefCountModeOf;

template<>
struct RefCountModeOf<UniqueOwnership> {
    using type = SingleThreadedRefCount;
};

template<typename RefCountMode>
struct RefCountModeOf<CopyOnWrite<RefCountMode> > {
    using type = RefCountMode;
};

// 引用计数操作(按计数模式重载; 线程安全模式使用原子操作)
inline void doCowAcquire(CowControl<ThreadSafeRefCount> *Control) noexcept {
    Control->RefCount.fetch_add(1, std::memory_order_relaxed);
}

inline void doCowAcquire(CowControl<SingleThreadedRefCount> *Control) noexcept {
    ++Control->RefCount;
}

/** @return 释放后计数是否归零(归零时由调用方回收堆块) */
inline bool isCowRelease(CowControl<ThreadSafeRefCount> *Control) noexcept {
    return Control->RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1;
}

inline bool isCowRelease(CowControl<SingleThreadedRefCount> *Control) noexcept {
    return --Control->RefCount == 0;
}

inline std::uint32_t getCowRefCountOf(CowControl<ThreadSafeRefCount> *Control) noexcept {
    return Control->RefCount.load(std::memory_order_relaxed);
}

inline std::uint32_t getCowRefCountOf(CowControl<SingleThreadedRefCount> *Control) noexcept {
    return Control->RefCount;
}
} // namespace string_detail

// BasicString 任何策略组合下都可 memcpy 搬迁: 对象内不存自指针, 无析构副作用
template<typename CharType, typename CowPolicy, typename SsoPolicy>
struct IsTriviallyRelocatable<BasicString<CharType, CowPolicy, SsoPolicy> > : std::true_type {
};
} // namespace infra

#endif //PICTOR_INFRA_POLICIES_HPP
