//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_MEMORYCOMMON_HPP
#define PICTOR_MEMORYCOMMON_HPP

#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <vector>
#include <memory>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <system_error>
#include <infra/common/Basic.hpp>
#include <infra/common/Exception.hpp>
#include <infra/memory/detail/MetadataBudget.hpp>

#undef max
#undef min

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#   include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#   include <immintrin.h>
#elif defined(__aarch64__) || defined(__arm__)
#   include <arm_acle.h>
#else
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

// 通过编译器注册宏来导入编译期设置:
#ifndef INFRA_MEM_ENABLE_LAZY_COMMIT
#define INFRA_MEM_ENABLE_LAZY_COMMIT 1
#endif

#ifndef INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING
#define INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING 0
#endif

#ifndef INFRA_MEM_ENABLE_DEBUG_GUARDS
#define INFRA_MEM_ENABLE_DEBUG_GUARDS 0
#endif

#ifndef INFRA_MEM_ENABLE_UAF_DETECTION
#define INFRA_MEM_ENABLE_UAF_DETECTION 0
#endif

#ifndef INFRA_MEM_CAPTURE_STACK
#define INFRA_MEM_CAPTURE_STACK 0
#endif

#ifndef INFRA_MEM_QUARANTINE_RELEASE_ONLY_ON_FLUSH
#define INFRA_MEM_QUARANTINE_RELEASE_ONLY_ON_FLUSH 0
#endif

// ---- 内存安全加固开关(H1/H2) ----
// 页级 guard page: 在 dedicated 分配的已提交区间两侧各放一整页 PROT_NONE,
// 越界访问在发生瞬间由 MMU 引爆(SIGSEGV), 而非 free 时字节比对.
#ifndef INFRA_MEM_ENABLE_GUARD_PAGES
#define INFRA_MEM_ENABLE_GUARD_PAGES 0
#endif

// 随机盐 canary: 守卫字节/投毒字节由每进程随机盐 + 每分配 AllocationId
// 派生(64-bit 派生), 取代固定常量模式, 消除"已知模式回放/伪造"类绕过.
#ifndef INFRA_MEM_ENABLE_RANDOM_CANARY
#define INFRA_MEM_ENABLE_RANDOM_CANARY 0
#endif

// 指针编码(内部元数据档): 空闲块内嵌 next 指针按(盐 ^ 块地址)混淆,
// freelist 被写坏时 pop 解码出非法地址, 由校验/断言立即截获.
#ifndef INFRA_MEM_ENABLE_POINTER_ENCODING
#define INFRA_MEM_ENABLE_POINTER_ENCODING 0
#endif


// ============================================================================
// 编译期开关与基础常量(内部实现): 由 CMake 经编译器宏导入, 供 infra::impl
// 内部各 TU 以非限定名引用; 公开头如需使用请经 infra::impl 限定.
// ============================================================================
namespace infra::impl {
inline constexpr bool MemoryCompileEnableDebugGuards            = INFRA_MEM_ENABLE_DEBUG_GUARDS != 0;
inline constexpr bool MemoryCompileEnableUseAfterFreeDetection  = INFRA_MEM_ENABLE_UAF_DETECTION != 0;
inline constexpr bool MemoryCompileCaptureStack                 = INFRA_MEM_CAPTURE_STACK != 0;
inline constexpr bool MemoryCompileQuarantineReleaseOnlyOnFlush = INFRA_MEM_QUARANTINE_RELEASE_ONLY_ON_FLUSH != 0;
inline constexpr bool MemoryCompileLazyCommit                   = INFRA_MEM_ENABLE_LAZY_COMMIT != 0;
inline constexpr bool MemoryCompileEnableInternalBenchTiming    = INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING != 0;
inline constexpr bool MemoryCompileEnableGuardPages             = INFRA_MEM_ENABLE_GUARD_PAGES != 0;
inline constexpr bool MemoryCompileEnableRandomCanary           = INFRA_MEM_ENABLE_RANDOM_CANARY != 0;
inline constexpr bool MemoryCompileEnablePointerEncoding        = INFRA_MEM_ENABLE_POINTER_ENCODING != 0;

inline constexpr uint8_t  AllocatedPattern  = 0xCD;
inline constexpr uint8_t  FreedPattern      = 0xDD;
inline constexpr uint8_t  FrontGuardPattern = 0xCD;
inline constexpr uint8_t  BackGuardPattern  = 0xFD;
inline constexpr uint32_t DebugHeaderMagic  = 0x504D454D; // "PMEM"
inline constexpr uint16_t InvalidSizeClass  = std::numeric_limits<uint16_t>::max();

// 受支持的最大对齐(1MB). 更大对齐会导致 dedicated 预留
// "请求尺寸 + 对齐" 的地址空间并整体提交(1GB 对齐 → 1GB+ commit, Windows
// 直接失败), 因此超出上限的请求按 value_too_large 拒绝.
inline constexpr size_t MaxSupportedAlignment = 1024 * 1024;
} // namespace infra::impl

// ============================================================================
// 命名空间约定: 本文件是 detail/ 实现头, 内部实现符号一律位于 infra::impl;
// 仅公共 API(被公开门面 MemoryAllocator.hpp / 引擎直接引用的类型)保留在
// infra —— 见各块的注释说明例外原因.
// ============================================================================
namespace infra::impl{
inline constexpr uint64_t SmallRegionReserveBytes            = 64 * 1024 * 1024;
inline constexpr uint64_t PageAllocatorMaxShardCount         = 64; // 页分配器分片上限
inline constexpr size_t   PageAllocatorMinShardCount         = 8; // 页分配器分片最小值
inline constexpr uint32_t PageAllocatorDecommitSampleMask    = 0x7; // decommit 采样掩码, 0x7 为 1/8 采样
inline constexpr size_t   PageAllocatorShardScale            = 2; // 页分配器分片相对硬件线程数的缩放倍数
inline constexpr size_t   PageAllocatorDecommitMinBytes      = 256u * 1024u; // decommit 的最小阈值字节.
inline constexpr size_t   PageAllocatorDecommitRegionDivisor = 128; // decommit 动态阈值分母：SmallRegionReserveBytes / 128.
inline constexpr size_t   PageAllocatorDecommitMinPages      = 64; // decommit 的最小页数阈值.
} // namespace infra::impl

namespace infra { // ---- 公共 API(公开门面 / 引擎直接引用) ----

/**
 * @brief 页级 guard page 模式(需编译开关 INFRA_MEM_ENABLE_GUARD_PAGES).
 * @note 显式 AllocationFlagGuardPage 标志总是优先于模式(小对象声明后升级为
 *       dedicated 路径); 模式仅控制自动应用: Dedicated = 全部大对象自动加
 *       guard page, Off/PerAllocation = 不自动. 关闭编译开关时恒为 Off.
 */
enum class GuardPageMode : uint8_t {
    Off,           // 关闭: 不使用 guard page(默认)
    Dedicated,     // 全部 dedicated(大对象)分配自动加 guard page
    PerAllocation, // 仅显式声明 AllocationFlagGuardPage 的分配
};

/** @brief 分配请求标志位(AllocationDescriptor::Flags). */
inline constexpr uint32_t AllocationFlagGuardPage = 1u << 0; // 请求页级 guard page

struct AllocatorConfig {
    size_t   ThreadCacheMaxBytes                   = 16u * 1024u * 1024u;
    uint16_t ThreadCacheMaxPerClass                = 1024;
    uint16_t RefillBatchSize                       = 64;
    size_t   SmallRegionReserveBytes               = 64u * 1024u * 1024u;
    // A: 每个中央池分片每类保留空 span 的字节目标(帧式突发工作集建议 >= 8*最大span字节).
    size_t   EmptySpanRetainBytes                  = 16u * 1024u * 1024u;
    size_t   DedicatedRegionReserveBytes           = 2u * 1024u * 1024u;
    bool     EnableHugePage                        = false;
    bool     EnableDedicatedRegionCache            = true;
    size_t   DedicatedRegionCacheLimitBytes        = 128u * 1024u * 1024u;
    size_t   DedicatedRegionCacheMaxEntriesPerSize = 8;
    size_t   UseAfterFreeQuarantineBytes           = 512u * 1024u;
    size_t   UseAfterFreeQuarantineMaxEntries      = 8192;
    int32_t  PreferredNumaNode                     = -1;
    // ---- 内存安全加固(H2) ----
    // 页级 guard page 模式(需编译开关; 运行时模式见 GuardPageMode).
    GuardPageMode GuardPages         = GuardPageMode::Off;
    // 随机盐 canary 运行时开关(编译开关关闭时恒无效).
    bool          EnableRandomCanary = true;
    // ---- 元数据预算(P5 接线; 经引擎 configure 传播到 MetadataBudget) ----
    // 核心/监控元数据硬预算; 监控侧软上限(存活映射 count-only 阈值、
    // 问题上限)由 MemoryTracker 以原子配置项维护(见 MemoryVisibility.hpp).
    size_t   MetadataCoreBudgetBytes     = impl::MetadataBudgetDefaultCoreBudgetBytes;
    size_t   MetadataObserverBudgetBytes = impl::MetadataBudgetDefaultObserverBudgetBytes;
    bool     MetadataBudgetEnforced      = true; // false = AccountingOnly(行为与旧版一致)
};
} // namespace infra

namespace infra::impl { // ---- 内部实现 ----

// @note: prefetch 在真正访问某块内存之前, 提前告诉 CPU 把对应缓存行加载到缓存中, 以减少后续读/写时的 cache miss 延迟
inline void prefetchRead(const void* Ptr) noexcept {
    if (!Ptr) {
        return;
    }

#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__))
    _mm_prefetch(reinterpret_cast<const char *>(Ptr), _MM_HINT_T0);
#elif defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(Ptr, 0, 3);
#endif
}

inline void prefetchWrite(const void* Ptr) noexcept {
    if (!Ptr) {
        return;
    }

#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(Ptr, 1, 3);
#else
    prefetchRead(Ptr);
#endif
}


/**
 * @note: TTAS Test-Test-And-Set:
 * 朴素的 TAS 问题:
 *   while (Locked.test_and_set(std::memory_order_acquire)) {
 *       // 空转
 *   }
 *
 * test_and_set 是一种 RMW(read-modify-write), 即要拿到缓存行的独占权.
 * 当多个核同时循环时, 这个锁变量所在的缓存行会在各个核的 L1/L2 之间来回弹跳,
 * 产生大量 cache coherence 流量, 即 cache line ping-pong. 而临界区越短, 这样的弹跳则越亏
 *
 * TTAS 则是解决上述问题的一种算法: 先只读地 test, 发现可能空闲了, 再 test_and_set
 *
 *   void lock() {
 *       // 快路径：直接抢一次
 *       if (!Locked.test_and_set(std::memory_order_acquire)) {
 *           return;
 *       }
 *
 *      // 慢路径：先只读轮询
 *       while (Locked.test(std::memory_order_relaxed)) {
 *           cpuRelax();   // pause / yield
 *       }
 *
 *       // 看到可能空闲, 再尝试原子抢
 *       while (Locked.test_and_set(std::memory_order_acquire)) {
 *           // 失败后退避
 *           while (Locked.test(std::memory_order_relaxed)) {
 *               cpuRelax();
 *           }
 *      }
 *   }
 *
 * 而 TTAS 这种方法并非公平抢占, 可能出现饥饿问题. 如果竞争线程真的很多的情况下, 当锁释放时,
 * 其同时被多个竞争者同时看到, 然后他们同时 test_and_set 缓存行在此弹跳.
 *
 * 所以 TTAS 适合竞争频率不激烈, 临界区短的情况. 这也是以下 SpanLock 的实现方式.
 *
 * @note: MAC 锁: MCS 来自 Mellor-Crummey 和 Scott 的论文, 其是一个队列自旋锁
 * 其核心思路是不让所有人盯着同一个锁变量, 而是让每个等待线程在自己的本地节点上自旋.前驱释放锁时, 只写后继的节点, 唤醒它
 * 但是在内存分配器中, 相对更适合使用 TTAS, 临界区短, 竞争不算激烈的场景
 */

inline constexpr uint32_t SpinLockInitialPauseCount = 4;    // 自旋锁初始暂停次数, 用于控制轻度竞争时忙等成本
inline constexpr uint32_t SpinLockMaxPauseCount     = 1024; // 暂停次数上限, 超过之后让出时间片避免空转
inline constexpr uint32_t SpinLockYieldThreshold    = 4;    // 连续几轮之后吃满 relax 之后才 yield

#if defined(__linux__) && defined(__GLIBC__)
struct SpinLock {
public:
    SpinLock() noexcept {
        pthread_spin_init(&Locked, PTHREAD_PROCESS_PRIVATE);
    }

    ~SpinLock() noexcept {
        pthread_spin_destroy(&Locked);
    }

    SpinLock(const SpinLock &) noexcept = delete;

    SpinLock &operator=(const SpinLock &) noexcept = delete;

    void lock() noexcept {
        pthread_spin_lock(&Locked);
    }

    void unlock() noexcept {
        pthread_spin_unlock(&Locked);
    }

    [[nodiscard]] bool tryLock() noexcept {
        return pthread_spin_trylock(&Locked) == 0;
    }

private:
    alignas(64) pthread_spinlock_t Locked = {};
};
#else
struct alignas(64) SpinLock {
    void lock() noexcept {
        // 快路径: 一次 RWM 直接拿到
        if (!Locked.test_and_set(std::memory_order_acquire)) {
            return;
        }

        // 慢路径: TTAS + 指数退避
        uint32_t FailRounds  = 0;
        uint32_t PauseBudget = SpinLockInitialPauseCount;
        for (;;) {
            // 只读轮询, 避免 RMW 造成的缓存行弹跳
            while (Locked.test(std::memory_order_relaxed)) {
                for (uint32_t i = 0; i < PauseBudget; ++i) {
                    relax();
                }
                if (PauseBudget < SpinLockMaxPauseCount) {
                    PauseBudget <<= 1;
                }
            }

            // 观察到可能空闲, 做一次 RMW 尝试
            if (!Locked.test_and_set(std::memory_order_acquire)) {
                return;
            }

            // 又失败：继续退避, 极端情况下才让出时间片
            if (PauseBudget >= SpinLockMaxPauseCount) {
                if (++FailRounds >= SpinLockYieldThreshold) {
                    std::this_thread::yield();
                    FailRounds = 0;
                }
            }
        }
    }

    void unlock() noexcept {
        // release 序即可：临界区内写须先于解锁可见, 无需 seq_cst 全屏障
        Locked.clear(std::memory_order_release);
    }

    [[nodiscard]] bool tryLock() noexcept {
        return !Locked.test_and_set(std::memory_order_acquire);
    }

private:
    std::atomic_flag Locked = ATOMIC_FLAG_INIT;
};
#endif


/**
 * @brief 事件发射重入防护: 观察者回调若经由分配器门面再次分配/释放,
 *        会重入事件总线造成递归(或死锁). 发射期间置位深度计数, 引擎管线
 *        据此跳过嵌套分配的事件广播与 turbo 降级.
 */
inline thread_local int MemoryEventEmitDepth = 0;

struct EventEmitScope {
    EventEmitScope() noexcept {
        ++MemoryEventEmitDepth;
    }

    ~EventEmitScope() noexcept {
        --MemoryEventEmitDepth;
    }

    EventEmitScope(const EventEmitScope &) = delete;

    EventEmitScope &operator=(const EventEmitScope &) = delete;
};

enum class AllocationStage : uint16_t {
    Prepare    = 0,
    Validate   = 1,
    Layout     = 2,
    Allocate   = 3,
    Initialize = 4,
    Notify     = 5,
    Return     = 6,
    Free       = 7,
    Destroy    = 8,
};
} // namespace infra::impl

namespace infra { // ---- 公共 API(事件/描述符/预热) ----

enum class MemoryEventType : uint8_t {
    Allocate,
    Deallocate,
    Reallocate,
    Reserve,
    Commit,
    Decommit,
    Release,
    ThreadCacheHit,
    ThreadCacheMiss,
    CentralFetch,
    CentralReturn,
    PageAllocate,
    PageFree,
    GuardCorruption,
    UseAfterFree,
    DoubleFree,
    ValidationError,
    HeapCorruption,
};

enum class AllocationLifetime : uint8_t {
    Default,    // 默认生命周期分配
    Transient,  // 短生命周期分配, 用于帧内临时分配
    Persistent, // 长生命周期分配, 用于存放跨帧的长期存活的资源, 例如关卡资源
};

struct AllocationDescriptor {
    size_t   Size         = 0;
    size_t   Alignment    = alignof(std::max_align_t);
    bool     IsZeroMemory = false;
    bool     IsNoThrow    = false;
    uint32_t FrameIndex   = 0;
    uint32_t ResourceId   = 0;
    uint32_t Flags        = 0; // AllocationFlagGuardPage 等
};

struct MemoryPrewarmRequest {
    size_t             Size           = 0;
    size_t             Alignment      = alignof(std::max_align_t);
    uint32_t           Count          = 0;
    uint32_t           ResourceId     = 0;
    bool               ZeroInitialize = false;
    AllocationLifetime Lifetime       = AllocationLifetime::Transient;
};

/**
 * @brief 运行时预热计划: 用启动期"慢初始化"换取运行期"零冷启动".
 * @note 与 prewarm() 的差别:
 *       * prewarm() 只在调用线程所属 shard 上物化 span, 并填充当前线程缓存;
 *       * warmup() 可按 shard 预创建 span(覆盖所有 worker 线程的首次分配),
 *         预填当前线程缓存, 并可预热 dedicated 大对象 region cache.
 *       冷启动的主要成本是: 64MB region reserve + span 页 commit + span 内
 *       逐块 freelist 构建 + 页表注册, 全部发生在"某 class 首次分配"时.
 *       预热即把这些一次性成本前移到启动阶段.
 */
struct AllocatorWarmupPlan {
    // 要预热的小对象尺寸(字节, 按 size class 向上取整); 空 = 全部 size class.
    std::vector<uint32_t> Sizes;
    // 每个活跃 shard 上为该 class 预创建的 span 数; 0 = 不预创建.
    uint32_t SpansPerShard = 1;
    // 预创建 span 的总字节预算(0 = 不限制). 超预算即停止创建.
    size_t MaxWarmupBytes = 0;
    // 当前线程每个 class 预填到线程缓存的块数; 0 = 不填充.
    uint32_t BlocksPerThreadCache = 0;
    // 预热 dedicated 大对象路径(分配/释放 1MB 填充 region cache).
    bool WarmDedicated = false;
};

struct AllocatorWarmupResult {
    size_t SpansCreated    = 0; // 预创建的 span 数.
    size_t BlocksFilled    = 0; // 预填进当前线程缓存的块数.
    size_t DedicatedWarmed = 0; // 预热 dedicated 路径的 region 次数.
    size_t BytesWarmed     = 0; // 预创建 span 的总字节数.
};
} // namespace infra

namespace infra::impl { // ---- 内部实现(管线布局/上下文) ----

struct AllocationLayout {
    size_t RequestedSize      = 0;
    size_t RequestedAlignment = alignof(std::max_align_t);

    size_t   TotalSize         = 0;
    size_t   HeaderSize        = 0;
    size_t   FrontGuard        = 0;
    size_t   BackGuard         = 0;
    size_t   UserOffset        = 0;
    size_t   BlockSize         = 0;
    uint16_t SizeClassIndex    = InvalidSizeClass;
    bool     IsSmallAllocation = false;
    // 页级 guard page: 已提交区间两侧各有一整页 PROT_NONE(仅 dedicated 路径).
    bool HasGuardPages = false;
    // 释放路径经页映射反查后与调用方传入 size 不符（已按真实 class 纠正）.
    // 失配时绕过 quarantine：块未被 poinson, 扫描会产生假 UAF 事件.
    bool LayoutWasCorrected = false;
};

struct AllocationMetadata {
    std::uint64_t   AllocationId = 0;
    uint32_t        StackId      = 0;
    std::thread::id ThreadId     = {};
    uint32_t        ResourceId   = 0;
    uint32_t        ArenaId      = 0;
    std::uint64_t   Timestamp    = 0;
    uint32_t        FrameIndex   = 0;
};

struct AllocationRuntime {
    std::byte* RawPtr            = nullptr;
    std::byte* UserPtr           = nullptr;
    void*      InternalHandle    = nullptr;
    bool       IsFromThreadCache = false;
    bool       IsFromCentralPool = false;
    bool       IsFromOS          = false;
};

struct AllocationResult {
    bool            IsSuccess = false;
    std::error_code ErrorCode;
};

struct AllocationContext {
    AllocationDescriptor Descriptor;
    AllocationLayout     Layout;
    AllocationMetadata   Metadata;
    AllocationRuntime    Runtime;
    AllocationResult     Result;
    AllocationStage      Stage = AllocationStage::Prepare;

    // 注: 非 constexpr —— std::error_code 的默认构造/赋值在 MSVC STL 中
    // 不是 constexpr(19.44 起 C3615 硬错误), 且本函数仅运行时调用.
    void reset() noexcept {
        Descriptor = {};
        Layout     = {};
        Metadata   = {};
        Runtime    = {};
        Result     = {};
        Stage      = AllocationStage::Prepare;
    }
};

struct DebugHeader {
    uint32_t      Magic              = 0;
    uint32_t      Version            = 1;
    std::uint64_t AllocationId       = 0;
    std::uint64_t RequestedSize      = 0;
    uint32_t      RequestedAlignment = 0;
    uint16_t      SizeClassIndex     = InvalidSizeClass;
    uint16_t      Reserved           = 0;
    uint32_t      FrontGuardBytes    = 0;
    uint32_t      BackGuardBytes     = 0;
    // H2: 每分配随机 canary 根值 = derive(Salt, AllocationId), 前后守卫字节与
    //     投毒字节均由此派生; 校验侧重派生并与该字段比对可检测 AllocationId
    //     被篡改(随机 canary 编译开启时有效, 否则恒 0).
    std::uint64_t Canary             = 0;
};
} // namespace infra::impl

namespace infra::impl { // ---- 内部实现: SecurityContext(H2 随机盐) ----

// ---- 随机盐安全上下文(H2) ----
// 每进程一份 64-bit 随机盐: 守卫 canary / 投毒字节 / 空闲块 next 指针编码
// 全部由盐派生. 惰性初始化(首次使用时), 不依赖引擎构造顺序.
struct SecurityContext {
    uint64_t Salt = 0;

    [[nodiscard]] static SecurityContext &instance() noexcept {
        static SecurityContext Ctx{generateSalt()};
        return Ctx;
    }

    // 固定用途标签, 使不同用途(前守卫/后守卫/投毒/编码)的派生互不相关.
    static constexpr uint64_t TagCanarySeed = 0x50494343545200A1ull; // "PICCTR.."
    static constexpr uint64_t TagFront      = 0x50494343545200A2ull;
    static constexpr uint64_t TagBack       = 0x50494343545200A3ull;
    static constexpr uint64_t TagFreed      = 0x50494343545200A4ull;
    static constexpr uint64_t TagAlloc      = 0x50494343545200A5ull;

    /** @brief 盐 + 用途标签 + 分配 id 派生 64-bit word(splitmix64 终混). */
    [[nodiscard]] uint64_t canaryWord(const uint64_t Tag, const uint64_t Nonce) const noexcept {
        uint64_t X = Salt ^ Tag ^ (Nonce * 0x9E3779B97F4A7C15ull);
        X ^= X >> 30;
        X *= 0xBF58476D1CE4E5B9ull;
        X ^= X >> 27;
        X *= 0x94D049BB133111EBull;
        return X ^ (X >> 31);
    }

    /** @brief 派生单字节(投毒/未初始化填充). */
    [[nodiscard]] uint8_t canaryByte(const uint64_t Tag, const uint64_t Nonce) const noexcept {
        return static_cast<uint8_t>(canaryWord(Tag, Nonce) >> 32);
    }

    /** @brief 空闲块内嵌 next 指针的混淆键(与块地址绑定). */
    [[nodiscard]] uint64_t linkMix(const void* Slot) const noexcept {
        return Salt ^ ((reinterpret_cast<uintptr_t>(Slot) >> 3) * 0x9E3779B97F4A7C15ull);
    }

private:
    [[nodiscard]] static uint64_t generateSalt() noexcept {
        uint64_t Seed = 0x504943435452D15Aull; // 固定基值: random_device 退化时仍非零
        try {
            std::random_device Rd;
            Seed ^= (static_cast<uint64_t>(Rd()) << 32) ^ static_cast<uint64_t>(Rd());
        }
        catch (...) {
            // 熵源不可用: 保留基值, 后续与进程地址/时钟混合
        }
        // 与进程地址空间随机化(ASLR)与时钟混合, 使同构进程间盐也互不相同.
        Seed ^= reinterpret_cast<uintptr_t>(&Seed) * 0x9E3779B97F4A7C15ull;
        Seed ^= static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        return Seed | 1u; // 防零盐
    }
};
} // namespace infra::impl

namespace infra::impl { // ---- 内部实现(管线概念/观察者支撑) ----

template<typename Stage>
concept CAllocationStage = requires(AllocationContext &Context) {
    { Stage::allocate(Context) } -> std::same_as<void>;
    { Stage::deallocate(Context) } -> std::same_as<void>;
};
} // namespace infra::impl

namespace infra { // ---- 公共 API(事件与观测) ----

struct MemoryEvent {
    MemoryEventType          Type         = MemoryEventType::Allocate;
    void*                    UserPtr      = nullptr;
    size_t                   Size         = 0;
    size_t                   Alignment    = 0;
    std::uint64_t            AllocationId = 0;
    std::uint64_t            Timestamp    = 0;
    std::thread::id          ThreadId{};
    uint32_t                 FrameIndex      = 0;
    uint32_t                 ResourceId      = 0;
    bool                     FromThreadCache = false;
    bool                     FromCentralPool = false;
    bool                     FromOS          = false;
    const impl::AllocationContext* Context  = nullptr;
};

/**
 * @brief 分配器运行期计数器快照(引擎内部各子系统的聚合统计).
 * @note 供诊断面板/遥测轮询; 由 MemoryAllocatorEngine::getRuntimeStats 填充.
 */
struct AllocatorRuntimeStatsSnapshot {
    size_t DedicatedAllocationCount  = 0;
    size_t DedicatedCacheBucketCount = 0;
    size_t DedicatedCacheBytes       = 0;
    size_t QuarantineEntryCount      = 0;
    size_t QuarantineBytes           = 0;

    size_t PageToSpanEntryCount = 0;

    size_t SpanObjectPoolAllocated  = 0;
    size_t SpanObjectPoolInUse      = 0;
    double SpanObjectPoolUsageRatio = 0.0;

    size_t RegionIndexRegionCount                = 0;
    size_t RegionIndexEntryCount                 = 0;
    size_t RegionIndexLevel1NodesUsed            = 0;
    size_t RegionIndexLevel1NodesCapacity        = 0;
    double RegionIndexLevel1UsageRatio           = 0.0;
    size_t RegionIndexLevel2NodesUsed            = 0;
    size_t RegionIndexLevel2NodesCapacity        = 0;
    double RegionIndexLevel2UsageRatio           = 0.0;
    size_t RegionIndexPoolExhaustionWarningCount = 0;

    // P5: 元数据预算统计(与游戏内存严格分账).
    impl::MetadataBudgetStats MetadataBudget{};
};

// ---- 堆一致性校验(H2) ---------------------------------------------------------
// 离线能力: 在 quiescent 点(无并发分配/释放)显式调用, 遍历内部结构
// (span/freelist/bucket/dedicated/quarantine/元数据预算)逐项校验一致性.

enum class HeapCheckMode : uint8_t {
    Structure, // L1: 结构一致性(链表/计数/归属/元数据预算)
    Full,      // L2: 结构 + 在用块内容(header/canary/前后守卫)
};

enum class EHeapIssueKind : uint8_t {
    Structure,   // 链表断裂/环/计数失配/归属越界
    Guard,       // 在用块 header/守卫损坏(仅 Full 模式)
    Dedicated,   // dedicated 记录/节点池不一致
    Quarantine,  // quarantine 计数/字节不一致
    Metadata,    // 元数据预算超限
    ThreadCache, // 线程缓存计数/链不一致
};

struct HeapIssue {
    EHeapIssueKind Kind    = EHeapIssueKind::Structure;
    std::uintptr_t Address = 0; // 关联地址(块/span/记录), 可为 0
    size_t         Size    = 0;
    char           Message[160] = {}; // 固定缓冲: 校验期间不分配引擎堆内存
};

struct HeapIntegrityReport {
    static constexpr size_t MaxIssues = 64;
    std::array<HeapIssue, MaxIssues> Issues   = {};
    size_t                           IssueCount = 0;
    size_t                           BlocksChecked = 0;
    bool                             Healthy = true;

    /** @brief 追加一条问题记录; 满容量时丢弃后续(有界). */
    void addIssue(const EHeapIssueKind Kind,
                  const std::uintptr_t Address,
                  const size_t Size,
                  const char* Message) noexcept {
        if (IssueCount >= MaxIssues || !Message) {
            return;
        }
        HeapIssue &Issue = Issues[IssueCount++];
        Issue.Kind       = Kind;
        Issue.Address    = Address;
        Issue.Size       = Size;
        std::snprintf(Issue.Message, sizeof(Issue.Message), "%s", Message);
        Healthy = false;
    }
};

template<typename Ty>
concept CMemoryObserver = requires(Ty &Observer, const MemoryEvent &Event) {
    { Observer.onMemoryEvent(Event) } -> std::same_as<void>;
};
} // namespace infra

namespace infra::impl { // ---- 内部实现(观察者条目/监控隔离分配器) ----

struct ObserverEntry {
    void* Object = nullptr;
    bool Enabled = true;
    size_t Active = 0;

    void (*Callback)(void*, const MemoryEvent &) = nullptr;
};

/**
 * @brief 监控隔离分配器(P2): 观察者/tracker 的容器内存经 MetadataBudget
 *        分配, 与游戏堆零交集, 并自带"分配期间抑制事件发射"护栏 ——
 *        元数据分配即使在事件发射之外发生, 也不会被引擎广播为分配事件,
 *        杜绝 tracker 自观测与持分片锁时的重入死锁.
 * @note 与 MetadataAllocator 同构(is_always_equal + 显式 rebind), 差别仅
 *       在于 acquire/release 全程持 EventEmitScope 抑制嵌套广播.
 */
template<typename Ty, impl::EMetadataCategory Category>
class ObserverAllocator {
public:
    using value_type = Ty;

    using is_always_equal = std::true_type;

    template<typename Other>
    struct rebind {
        using other = ObserverAllocator<Other, Category>;
    };

    constexpr ObserverAllocator() noexcept = default;

    template<typename Other>
    constexpr ObserverAllocator(const ObserverAllocator<Other, Category> &) noexcept {
    }

    [[nodiscard]] Ty *allocate(const size_t Count) {
        if (Count > std::numeric_limits<size_t>::max() / sizeof(Ty)) [[unlikely]] {
            throwBadAllocException();
        }

        const size_t    Bytes     = (Count == 0 ? 1 : Count) * sizeof(Ty);
        EventEmitScope  Suppress; // 护栏: 本分配及其嵌套分配不进事件总线
        void *          Ptr       = impl::MetadataBudget::self().acquire(Category, Bytes, alignof(Ty));
        if (!Ptr) {
            throwBadAllocException();
        }
        return static_cast<Ty *>(Ptr);
    }

    void deallocate(Ty *Ptr, const size_t Count) noexcept {
        EventEmitScope Suppress;
        impl::MetadataBudget::self().release(Category, Ptr, (Count == 0 ? 1 : Count) * sizeof(Ty));
    }

    template<typename Other>
    [[nodiscard]] constexpr bool operator==(const ObserverAllocator<Other, Category> &) const noexcept {
        return true;
    }

    template<typename Other>
    [[nodiscard]] constexpr bool operator!=(const ObserverAllocator<Other, Category> &) const noexcept {
        return false;
    }
};
} // namespace infra::impl

namespace infra { // ---- 公共 API(事件总线, 公开门面 getEventBus 返回) ----

class MemoryEventBus {
public:
    // @note: 快照惰性创建(bind 时按需分配)。不能在构造器中 make_shared:
    //        全局 operator new 被替换后, 引擎构造期的任何堆分配都会重入
    //        MemoryAllocatorEngine::self() 造成"函数内静态对象递归初始化".
    MemoryEventBus() = default;

    template<CMemoryObserver ObserverType>
    void bind(ObserverType &Observer) {
        impl::EventEmitScope EmitScope;
        // P2: 快照与条目改经 ObserverAllocator(监控隔离) —— 绑定期的少量
        // 分配不再走系统 new; 分配期间由 EventEmitScope + ObserverAllocator
        // 双重护栏抑制事件发射, 与 emit 的锁无自死锁可能.
        auto Entry = std::allocate_shared<impl::ObserverEntry>(EntryAllocator{});
        Entry->Object   = &Observer;
        Entry->Callback = [](void* object, const MemoryEvent &event) {
            static_cast<ObserverType *>(object)->onMemoryEvent(event);
        };

        // bind/unbind 内部的快照复制会经元数据预算分配: 抑制嵌套事件发射,
        // 避免与 emit 的锁形成自死锁.
        std::lock_guard SnapshotLock(SnapshotMutex);
        auto Next = std::allocate_shared<Entries>(EntriesAllocator{});
        if (Snapshot) {
            for (const auto &Existing : *Snapshot) {
                if (!Existing->Enabled && Existing->Active == 0) continue;
                if (Existing->Object == &Observer) {
                    // L7 修复: 在途回调未排空时重绑同一 observer, 直接重新启用
                    // 而非静默丢弃, 否则 observer 会永久处于禁用状态.
                    Existing->Enabled = true;
                    HasObservers.store(true, std::memory_order_relaxed);
                    return;
                }
                Next->push_back(Existing);
            }
        }
        Next->push_back(Entry);
        Snapshot = std::move(Next);
        HasObservers.store(!Snapshot->empty(), std::memory_order_relaxed);
    }

    /** @brief 停止新回调；返回 false 时仍有在途调用，必须保留对象并在回调外再次解绑。 */
    template<CMemoryObserver ObserverType>
    [[nodiscard]] bool unbind(ObserverType &Observer) {
        const bool InCallback = impl::MemoryEventEmitDepth != 0;
        impl::EventEmitScope EmitScope;
        std::unique_lock Lock(SnapshotMutex);
        if (!Snapshot) return true;
        for (auto Entry : *Snapshot) {
            if (Entry->Object != &Observer) continue;
            Entry->Enabled = false;
            HasObservers.store(std::any_of(Snapshot->begin(), Snapshot->end(),
                [](const auto &Slot) { return Slot->Enabled; }), std::memory_order_relaxed);
            if (InCallback) return Entry->Active == 0;
            Drained.wait(Lock, [&] { return Entry->Active == 0; });
            return true;
        }
        return true;
    }

    /**
     * @brief 快速判断是否存在已绑定的观测器.
     * @note 热路径（每次 allocate/deallocate）会调用此接口，因此只做一次 relaxed
     *       原子读; 快照复制仅在观测器存在时于 emit 内进行.
     */
    [[nodiscard]] bool hasObservers() const noexcept {
        return HasObservers.load(std::memory_order_relaxed);
    }

    /**
     * @brief 向全部已绑定观察者广播事件.
     * @note 契约：观察者回调必须同步消费事件（Event.Context 为分配调用栈上的
    *       指针，仅在回调期间有效）；同线程嵌套事件被抑制。
    *       任何从回调抛出的异常都会被吞掉，以保证分配/释放路径
     *       永远不会因观察者而展开.本函数 noexcept.
     */
    void emit(const MemoryEvent &Event) const noexcept {
        if (impl::MemoryEventEmitDepth != 0 || !hasObservers()) {
            return;
        }

        // 发射期间重入防护: 观察者回调内的分配/释放不再级联广播
        // (嵌套事件被引擎管线跳过), 杜绝观察者自递归与潜在死锁.
        impl::EventEmitScope Scope;

        // @note: libc++ 22 等工具链未实现 std::atomic<std::shared_ptr>
        //        (C++20 P0718), 改用短互斥保护的快照复制; 仅在存在观察者时
        //        才取锁。回调在锁外执行，进入回调前重新检查订阅状态。
        std::shared_ptr<const Entries> RetSnapshot;
        {
            std::lock_guard Lock(SnapshotMutex);
            RetSnapshot = Snapshot;
        }
        if (!RetSnapshot) {
            return;
        }

        for (const auto &Entry: *RetSnapshot) {
            {
                std::lock_guard Lock(SnapshotMutex);
                if (!Entry->Enabled) continue;
                ++Entry->Active;
            }
#if HAS_EXCEPTIONS
            try {
                Entry->Callback(Entry->Object, Event);
            }
            catch (...) {
                // 观察者异常被吞掉：分配路径不可展开
            }
#else
            // 无异常构建：观察者必须自行保证不抛出
            Entry->Callback(Entry->Object, Event);
#endif
            {
                std::lock_guard Lock(SnapshotMutex);
                if (--Entry->Active == 0 && !Entry->Enabled) Drained.notify_all();
            }
        }
    }

private:
    using EntryAllocator   = impl::ObserverAllocator<impl::ObserverEntry, impl::EMetadataCategory::EventBus>;
    using EntriesAllocator = impl::ObserverAllocator<std::shared_ptr<impl::ObserverEntry>, impl::EMetadataCategory::EventBus>;
    using Entries          = std::vector<std::shared_ptr<impl::ObserverEntry>, EntriesAllocator>;
    mutable std::condition_variable Drained;
    mutable std::mutex                                               SnapshotMutex;
    std::shared_ptr<const Entries>                                   Snapshot;
    std::atomic<bool>                                                HasObservers = false;
};
}


#endif //PICTOR_MEMORYCOMMON_HPP
