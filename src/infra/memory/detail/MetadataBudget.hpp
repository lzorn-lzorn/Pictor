//
// MetadataBudget.hpp — 元数据预算与自举隔离(接口 + 轻量内联记账)
//
// 统一"元数据预算"概念: 所有分配器元数据(span 池 / dedicated 节点 / 页表 /
// region cursor / 线程缓存 / tracker 映射)都从本预算分配与记账, 与游戏堆
// 严格隔离 —— 内部分配只经 BootstrapArena(AccountingOnly)或直接
// VirtualMemory(Enforced), 绝不经过 operator new / 引擎管线 / 事件总线.
//
// 分层:
//   MetadataBudget
//     ├─ P0 AccountingOnly(默认): 分配直通 BootstrapArena, 仅按类别记账,
//     │     行为与现状完全一致, 可先行插桩验证记账口径闭合;
//     └─ P1 Enforced(引擎启动时按 AllocatorConfig 配置): 自有 chunk arena,
//           按"类别上限 + 总预算"硬性拒绝(返回 nullptr, 由调用方失败关闭).
//
// 两类分配:
//   * acquire/release        —— 通用元数据(容器节点/小块书): 共享 bump
//      arena, 单调不回缩, 但受硬预算约束;
//   * acquireChunk/releaseChunk —— 大块池元数据(span 对象池 chunk /
//     dedicated 节点 chunk / 页表 L2 / region cursor): 每次一个独立
//     VirtualRegion, 可整块归还系统(P4 对象池缩容 / 空 region 回收).
//
// 记账口径: 按【请求字节】(不含对齐 padding)计入类别与总量, 保证
//   MetadataAllocator::deallocate(Count * sizeof(Ty)) 与分配侧严格对称;
//   padding 属内部碎片, 由 ChunkCount * ChunkBytes 与
//   VirtualMemory::getStatistics 呈现.
//
// P2/P3 的监控软上限(存活映射 count-only 阈值、问题上限)与既有
// FreedHistoryLimit/MaxTimelineEntries 一样属于 tracker 局部策略, 由
// MemoryTracker 以原子配置项维护, 不进入本配置(单一职责: 硬预算记账).
//

#ifndef PICTOR_METADATABUDGET_HPP
#define PICTOR_METADATABUDGET_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>

#include <infra/common/Exception.hpp>
#include <infra/memory/detail/BootstrapAllocator.hpp>

// P1 验收所需的元数据 OOM 注入钩子(测试构建经编译器注册宏开启, 与
// INFRA_MEM_ENABLE_DEBUG_GUARDS 等开关同一模式; 须经 CMake 以 PUBLIC
// 定义同时传给库与测试, 保证 ODR 一致):
#ifndef INFRA_MEM_METADATA_BUDGET_TEST_HOOKS
#define INFRA_MEM_METADATA_BUDGET_TEST_HOOKS 0
#endif

namespace pictor::infra::impl{

inline constexpr bool MetadataBudgetCompileTestHooks = INFRA_MEM_METADATA_BUDGET_TEST_HOOKS != 0;

inline constexpr size_t MetadataBudgetDefaultChunkBytes          = DefaultChunkBytes;            // 1 MiB(复用 BootstrapArena 常量)
inline constexpr size_t MetadataBudgetMinChunkBytes              = MinChunkBytes;                // 64 KiB
inline constexpr size_t MetadataBudgetDefaultCoreBudgetBytes     = 64u * 1024u * 1024u;          // 核心元数据硬预算
inline constexpr size_t MetadataBudgetDefaultObserverBudgetBytes = 32u * 1024u * 1024u;          // 监控元数据软预算(Observer tier 总上限)

/**
 * @brief 元数据类别: 每个类别独立记账(Used/Peak/Limit/ChunkCount/BulkCount).
 * @note Core 类别正确性必需、硬预算; Observer 类别软预算、可降级.
 *       新增类别时同步更新 metadataCategoryTier 与 categoryLimitOverride.
 */
enum class EMetadataCategory : uint8_t {
    SpanPool,         // CentralPool::MemSpan 对象池
    PageTableL2,      // PageToSpanTable 二级 chunk(2MB/块)
    DedicatedNode,    // DedicatedAllocationNode 节点 chunk
    DedicatedMapNode, // dedicated unordered_map 节点池(64B 槽 + 桶数组)
    RegionCursor,     // PageAllocator::Shard[] 数组与 RegionCursor
    RegionIndex,      // RegionIndex 节点(现为定长内联; 预留独立口径)
    ThreadCache,      // 每线程 ThreadCache 对象
    EventBus,         // 观察者快照/ObserverEntry(绑定低频)
    TrackerActive,    // MemoryTracker 存活映射
    TrackerFreed,     // 已释放历史映射 + FreedOrder
    TrackerTimeline,  // 时间线
    TrackerIssues,    // 问题记录 + 字符串 payload
    LeakDetector,     // MemoryLeakDetectorObserver 映射
    StatsObserver,    // MemoryStatisticsObserver 尺寸映射
    ReportScratch,    // flush/getReport 瞬态缓冲(预留)
    CategoryCount,
};

inline constexpr size_t MetadataCategoryCount = static_cast<size_t>(EMetadataCategory::CategoryCount);

/**
 * @brief 元数据分层: Core 走硬预算, Observer 走软预算.
 */
enum class EMetadataTier : uint8_t {
    Core,
    Observer,
};

/**
 * @brief 预算工作模式.
 */
enum class EMetadataBudgetMode : uint8_t {
    AccountingOnly, // P0: 直通 BootstrapArena + 只记账(行为与现状一致)
    Enforced,       // P1: 自有 chunk arena + 硬预算拒绝
};

/** @brief 类别 -> 分层映射(Core 类别需逐一声明, 其余默认 Observer). */
[[nodiscard]] constexpr EMetadataTier metadataCategoryTier(const EMetadataCategory Cat) noexcept {
    switch (Cat) {
        case EMetadataCategory::SpanPool:
        case EMetadataCategory::PageTableL2:
        case EMetadataCategory::DedicatedNode:
        case EMetadataCategory::DedicatedMapNode:
        case EMetadataCategory::RegionCursor:
        case EMetadataCategory::RegionIndex:
        case EMetadataCategory::ThreadCache:
            return EMetadataTier::Core;
        default:
            return EMetadataTier::Observer;
    }
}

/**
 * @brief 元数据预算运行时配置.
 * @usage 引擎启动时按 AllocatorConfig 派生并调用 configureBeforeFirstUse();
 *        P0 阶段可不配置(默认 AccountingOnly). 晚配置返回 false.
 */
struct MetadataBudgetConfig {
    size_t CoreBudgetBytes     = MetadataBudgetDefaultCoreBudgetBytes;     // 核心元数据硬上限
    size_t ObserverBudgetBytes = MetadataBudgetDefaultObserverBudgetBytes; // 监控元数据总上限
    size_t ChunkBytes          = MetadataBudgetDefaultChunkBytes;          // 自有 arena 每 chunk 字节数

    // 每类别独立硬上限(0 = 仅受所属 tier 总预算约束).
    size_t SpanPoolLimitBytes         = 0;
    size_t PageTableLimitBytes        = 0;
    size_t DedicatedNodeLimitBytes    = 0;
    size_t DedicatedMapNodeLimitBytes = 0;
    size_t RegionCursorLimitBytes     = 0;
    size_t RegionIndexLimitBytes      = 0;
    size_t ThreadCacheLimitBytes      = 0;
};

/** @brief 类别 -> 独立硬上限字段(供 getLimit 查询; 0 回退 tier 总预算). */
[[nodiscard]] constexpr size_t categoryLimitOverride(const EMetadataCategory Cat, const MetadataBudgetConfig &Config) noexcept {
    switch (Cat) {
        case EMetadataCategory::SpanPool:         return Config.SpanPoolLimitBytes;
        case EMetadataCategory::PageTableL2:      return Config.PageTableLimitBytes;
        case EMetadataCategory::DedicatedNode:    return Config.DedicatedNodeLimitBytes;
        case EMetadataCategory::DedicatedMapNode: return Config.DedicatedMapNodeLimitBytes;
        case EMetadataCategory::RegionCursor:     return Config.RegionCursorLimitBytes;
        case EMetadataCategory::RegionIndex:      return Config.RegionIndexLimitBytes;
        case EMetadataCategory::ThreadCache:      return Config.ThreadCacheLimitBytes;
        default:                                  return 0;
    }
}

/**
 * @brief 整块元数据内存的句柄(acquireChunk 返回 / releaseChunk 收回).
 * @note 契约: Ptr/Bytes 必须与对应 acquireChunk 的返回严格一致;
 *       Enforced 模式下该区域是独占 VirtualRegion, 可安全归还系统.
 */
struct MetadataChunk {
    void *Base = nullptr;
    size_t Bytes = 0;

    [[nodiscard]] bool isValid() const noexcept {
        return Base != nullptr && Bytes != 0;
    }
};

/**
 * @brief 元数据预算统计快照(供 HUD/遥测/报告, 与游戏内存严格分账).
 * @note 各原子独立读取, 快照非事务性(与 getRuntimeStats 现有口径一致).
 */
struct MetadataBudgetStats {
    size_t TotalUsed     = 0;
    size_t TotalPeak     = 0;
    size_t TotalLimit    = 0;
    size_t ChunkCount    = 0; // 共享 bump arena 的 chunk 数(单调)
    size_t BulkChunkCount = 0; // 存活中的整块 region 数(acquireChunk - releaseChunk)
    size_t RejectedCount = 0;  // 因预算拒绝的累计次数(AccountingOnly 下恒 0)

    std::array<size_t, MetadataCategoryCount> CategoryUsed{};
    std::array<size_t, MetadataCategoryCount> CategoryPeak{};
    std::array<size_t, MetadataCategoryCount> CategoryLimit{};
    std::array<size_t, MetadataCategoryCount> CategoryChunkCount{};
    std::array<size_t, MetadataCategoryCount> CategoryBulkCount{};

    bool                BudgetEnforced = false;
    EMetadataBudgetMode Mode           = EMetadataBudgetMode::AccountingOnly;
};

/**
 * @brief 统一元数据预算: 所有分配器元数据的唯一分配/记账入口.
 * @note 全部接口线程安全、不抛异常、不发射事件; 内部分配只经
 *       BootstrapArena(AccountingOnly)或直接 VirtualMemory(Enforced),
 *       绝不经过 operator new / 引擎管线 / 事件总线(自举隔离).
 *
 *       快路径(Enforced)为无锁 CAS bump, 慢路径(grow)持 GrowMutex;
 *        预算按【请求字节】原子预留与记账(B2), padding 属内部碎片不进预算.
 */
class MetadataBudget {
public:
    MetadataBudget(const MetadataBudget &) = delete;
    MetadataBudget &operator=(const MetadataBudget &) = delete;

    /**
     * @brief 全局单例(静态存储 + placement new, 不走系统 new, 同引擎 self()).
     */
    [[nodiscard]] static MetadataBudget &self() noexcept;

    /**
     * @brief 首次使用前配置预算与工作模式.
     * @param InConfig const MetadataBudgetConfig& 预算配置.
     * @param Mode EMetadataBudgetMode 工作模式(默认 Enforced).
     * @return 配置已接受时为 true; 已关闭配置或参数无效时为 false.
     * @note 契约与 AllocatorFacade::configure 一致: 首次 acquire 前调用;
     *       P0 插桩(仅 accountAllocation)不要求配置.
     */
    static bool configureBeforeFirstUse(
        const MetadataBudgetConfig &InConfig,
        EMetadataBudgetMode         Mode = EMetadataBudgetMode::Enforced);

    [[nodiscard]] static const MetadataBudgetConfig &getConfig() noexcept;
    [[nodiscard]] static EMetadataBudgetMode getMode() noexcept;
    [[nodiscard]] static bool isBudgetEnforced() noexcept;

    /**
     * @brief 从元数据预算中分配 Size 字节(共享 bump arena).
     * @param Cat EMetadataCategory 记账类别.
     * @param Size size_t 请求字节(按请求字节记账, 不含 padding).
     * @param Alignment size_t 对齐(须为 2 的幂; 归一化到至少 max_align_t).
     * @return 块指针; 超预算/自举源耗尽时返回 nullptr(调用方失败关闭).
     * @note AccountingOnly 直通 BootstrapArena 并记账; Enforced 走自有
     *       chunk arena 且超预算硬拒绝(RejectedCount 递增). bump arena
     *       单调不回缩, 由硬预算约束总量.
     */
    [[nodiscard]] void *acquire(EMetadataCategory Cat, size_t Size, size_t Alignment) noexcept;

    /**
     * @brief 归还元数据内存并扣减记账.
     * @param Cat EMetadataCategory 分配时使用的类别.
     * @param Ptr void* acquire 返回的指针(可为 nullptr, 安全 no-op).
     * @param Size size_t 分配时记录的请求字节(须与 acquire 的 Size 一致).
     * @note bump arena 不回缩, 仅扣账; 记账下溢表明插桩口径错误(与分配
     *       不成对), 当前钳制到 0 并保持静默. 整块回收用 releaseChunk.
     */
    void release(EMetadataCategory Cat, void *Ptr, size_t Size) noexcept;

    /**
     * @brief 分配一块独占的元数据 region(供大块池元数据, 可整块回缩).
     * @param Cat EMetadataCategory 记账类别.
     * @param Bytes size_t 请求字节(>0; 向上对齐到系统页).
     * @param Alignment size_t 对齐(须 ≤ 系统页大小, reserve 返回页对齐基址).
     * @return MetadataChunk 块句柄; 失败时 isValid()==false.
     * @note Enforced 下为独立 reserveAndCommit region, 超预算硬拒绝;
     *       AccountingOnly 下直通 BootstrapArena(回缩退化为仅扣账).
     */
    [[nodiscard]] MetadataChunk acquireChunk(EMetadataCategory Cat, size_t Bytes, size_t Alignment) noexcept;

    /**
     * @brief 归还 acquireChunk 取得的整块 region 并扣减记账.
     * @param Cat EMetadataCategory 分配时使用的类别.
     * @param Chunk const MetadataChunk& acquireChunk 返回的句柄(须严格一致).
     * @note Enforced 下 decommit + 归还地址空间给系统(P4 对象池缩容/空
     *       region 回收的落点); AccountingOnly 下仅扣账(BootstrapArena
     *       单调不可回缩).
     */
    void releaseChunk(EMetadataCategory Cat, const MetadataChunk &Chunk) noexcept;

    // ---- P0 插桩(不改变分配来源时使用; acquire 内部等价调用) ----

    /** @brief 记账一笔外部元数据分配(如现有 BootstrapArena 调用点). */
    static void accountAllocation(EMetadataCategory Cat, size_t Bytes) noexcept;

    /** @brief 记账一笔外部元数据释放(与 accountAllocation 严格成对). */
    static void accountDeallocation(EMetadataCategory Cat, size_t Bytes) noexcept;

    // ---- 只读统计 ----

    [[nodiscard]] size_t getUsed(EMetadataCategory Cat) const noexcept;
    [[nodiscard]] size_t getPeak(EMetadataCategory Cat) const noexcept;
    [[nodiscard]] size_t getLimit(EMetadataCategory Cat) const noexcept;
    [[nodiscard]] size_t getChunkCount(EMetadataCategory Cat) const noexcept;
    [[nodiscard]] size_t getBulkChunkCount(EMetadataCategory Cat) const noexcept;
    [[nodiscard]] size_t getTotalUsed() const noexcept;
    [[nodiscard]] size_t getTotalPeak() const noexcept;
    [[nodiscard]] size_t getTotalLimit() const noexcept;
    [[nodiscard]] size_t getRejectedCount() const noexcept;
    [[nodiscard]] MetadataBudgetStats getStats() const noexcept;

#if INFRA_MEM_METADATA_BUDGET_TEST_HOOKS
    /**
     * @brief 测试钩子: 使指定类别接下来的 RejectCount 次 acquire/acquireChunk
     *        强制返回失败(不改变预算, 自动耗尽后恢复).
     * @usage 仅测试构建开启, 用于验证各调用点的元数据 OOM 失败关闭与
     *        部分注册回滚(如 CentralPool::registerSpanPages 的撤销路径).
     */
    static void injectRejection(EMetadataCategory Cat, uint64_t RejectCount) noexcept;

    /** @brief 清除指定类别的注入状态(全部类别传 CategoryCount 之外的哨兵不可用, 逐类清除). */
    static void clearRejectionInjection() noexcept;
#endif

private:
    /**
     * @brief 自有 arena 的 chunk 描述(与 BootstrapArena::Chunk 同构):
     *        chunk 头放置于保留区域首部(placement new), 载荷随 Offset bump.
     */
    struct Chunk {
        std::byte *        Data     = nullptr;
        size_t             Capacity = 0;
        Chunk *            Next     = nullptr; // 上一块(链表头插入)
        std::atomic<size_t> Offset  = {0};     // 已使用字节数(相对 Data)
    };

    MetadataBudget() noexcept = default;
    ~MetadataBudget() noexcept = default;

    /**
     * @brief 预算预检(Enforced): 类别上限与总预算都要装得下 Size + 最大
     *        padding; 通过后才尝试 bump. 注入钩子亦在此拒绝.
     */
    [[nodiscard]] bool checkBudget(EMetadataCategory Cat, size_t Bytes) const noexcept;

    /**
     * @brief 原子预算预留(Enforced, B2): fetch_add 占用配额, 超限回滚.
     * @note 成功后须在失败路径用 accountDeallocation 归还; 成功路径不再
     *       调用 accountAllocation(峰值已在此更新).
     */
    [[nodiscard]] bool reserveBudget(EMetadataCategory Cat, size_t Bytes) noexcept;

    /** @brief 慢路径扩容: 直接 VirtualMemory::reserve/commit, 锁内执行. */
    [[nodiscard]] bool growLocked(EMetadataCategory Cat, size_t MinBytes) noexcept;

    /** @brief 快路径: 无锁 CAS bump 指定类别的当前 chunk. */
    [[nodiscard]] void *tryBumpCurrentChunk(EMetadataCategory Cat, size_t Size, size_t Alignment) noexcept;

    MetadataBudgetConfig Config{};
    EMetadataBudgetMode  Mode = EMetadataBudgetMode::AccountingOnly;
    std::atomic<bool>    ConfigurationClosed = false;

    // 每类别 Used/Peak 各占独立缓存行: 记账热路径与统计轮询互不弹跳.
    struct CategoryCell {
        alignas(64) std::atomic<size_t> Used{0};
        alignas(64) std::atomic<size_t> Peak{0};
        std::atomic<size_t>             ChunkCount{0}; // 共享 bump arena chunk 数(单调)
        std::atomic<size_t>             BulkCount{0};  // 存活中的整块 region 数
    };
    std::array<CategoryCell, MetadataCategoryCount> Cells{};
    std::atomic<size_t>                             TotalUsed{0};
    std::atomic<size_t>                             TotalPeak{0};
    // 拒绝计数与注入钩子在 const 预算预检中也要写入, 故为 mutable.
    mutable std::atomic<size_t>                     RejectedCount{0};

    std::mutex                                                GrowMutex{};   // 仅保护 growLocked(兼作配置互斥)
    std::array<std::atomic<Chunk *>, MetadataCategoryCount>   CurrentChunks{};
    std::array<Chunk *, MetadataCategoryCount>                ChunkLists{};  // 全部 chunk(诊断; 仅 GrowMutex 下读写)

#if INFRA_MEM_METADATA_BUDGET_TEST_HOOKS
    mutable std::array<std::atomic<uint64_t>, MetadataCategoryCount> RejectionInjectionRemaining{}; // 剩余"强制拒绝"次数
#endif
};

// ---------------- 内联实现: 单例与只读统计 ----------------

inline MetadataBudget &MetadataBudget::self() noexcept {
    // 自举安全: 单例放置于静态存储(placement new), 不走全局 operator new.
    struct StorageBlock {
        alignas(MetadataBudget) std::byte Data[sizeof(MetadataBudget)];
    };

    static StorageBlock          Storage;
    static MetadataBudget *Instance = new (Storage.Data) MetadataBudget();
    return *Instance;
}

inline EMetadataBudgetMode MetadataBudget::getMode() noexcept {
    return self().Mode;
}

inline bool MetadataBudget::isBudgetEnforced() noexcept {
    return getMode() == EMetadataBudgetMode::Enforced;
}

inline const MetadataBudgetConfig &MetadataBudget::getConfig() noexcept {
    // @note 配置写入仅发生在 configureBeforeFirstUse(任何并发使用之前),
    //       之后只读; 与引擎 getConfig 同契约.
    return self().Config;
}

inline size_t MetadataBudget::getUsed(const EMetadataCategory Cat) const noexcept {
    return Cells[static_cast<size_t>(Cat)].Used.load(std::memory_order_relaxed);
}

inline size_t MetadataBudget::getPeak(const EMetadataCategory Cat) const noexcept {
    return Cells[static_cast<size_t>(Cat)].Peak.load(std::memory_order_relaxed);
}

inline size_t MetadataBudget::getLimit(const EMetadataCategory Cat) const noexcept {
    const size_t Override = categoryLimitOverride(Cat, Config);
    if (Override != 0) {
        return Override;
    }
    return metadataCategoryTier(Cat) == EMetadataTier::Core
               ? Config.CoreBudgetBytes
               : Config.ObserverBudgetBytes;
}

inline size_t MetadataBudget::getChunkCount(const EMetadataCategory Cat) const noexcept {
    return Cells[static_cast<size_t>(Cat)].ChunkCount.load(std::memory_order_relaxed);
}

inline size_t MetadataBudget::getBulkChunkCount(const EMetadataCategory Cat) const noexcept {
    return Cells[static_cast<size_t>(Cat)].BulkCount.load(std::memory_order_relaxed);
}

inline size_t MetadataBudget::getTotalUsed() const noexcept {
    return TotalUsed.load(std::memory_order_relaxed);
}

inline size_t MetadataBudget::getTotalPeak() const noexcept {
    return TotalPeak.load(std::memory_order_relaxed);
}

inline size_t MetadataBudget::getTotalLimit() const noexcept {
    // B4 修复: 两预算相加可能回绕为 0(超限拒绝一切), 饱和到 size_t 上限.
    const size_t Core     = Config.CoreBudgetBytes;
    const size_t Observer = Config.ObserverBudgetBytes;
    return Core > std::numeric_limits<size_t>::max() - Observer
               ? std::numeric_limits<size_t>::max()
               : Core + Observer;
}

inline size_t MetadataBudget::getRejectedCount() const noexcept {
    return RejectedCount.load(std::memory_order_relaxed);
}

inline MetadataBudgetStats MetadataBudget::getStats() const noexcept {
    MetadataBudgetStats Stats;
    Stats.TotalUsed      = getTotalUsed();
    Stats.TotalPeak      = getTotalPeak();
    Stats.TotalLimit     = getTotalLimit();
    Stats.ChunkCount     = 0;
    Stats.BulkChunkCount = 0;
    Stats.RejectedCount  = getRejectedCount();
    Stats.BudgetEnforced = Mode == EMetadataBudgetMode::Enforced;
    Stats.Mode           = Mode;

    for (size_t I = 0; I < MetadataCategoryCount; ++I) {
        const EMetadataCategory Cat = static_cast<EMetadataCategory>(I);
        Stats.CategoryUsed[I]       = getUsed(Cat);
        Stats.CategoryPeak[I]       = getPeak(Cat);
        Stats.CategoryLimit[I]      = getLimit(Cat);
        Stats.CategoryChunkCount[I] = getChunkCount(Cat);
        Stats.CategoryBulkCount[I]  = getBulkChunkCount(Cat);
        Stats.ChunkCount += Stats.CategoryChunkCount[I];
        Stats.BulkChunkCount += Stats.CategoryBulkCount[I];
    }
    return Stats;
}

// ---------------- 内联实现: P0 记账插桩 ----------------

namespace {
// 私有辅助: 峰值更新(relaxed CAS 循环, 与 MemoryStatisticsObserver::updatePeak 同型).
inline void updateMetadataPeak(std::atomic<size_t> &Peak, const size_t Value) noexcept {
    size_t Current = Peak.load(std::memory_order_relaxed);
    while (Value > Current && !Peak.compare_exchange_weak(Current, Value, std::memory_order_relaxed)) {
    }
}
} // namespace

inline void MetadataBudget::accountAllocation(const EMetadataCategory Cat, const size_t Bytes) noexcept {
    MetadataBudget &Budget = self();

    CategoryCell &Cell = Budget.Cells[static_cast<size_t>(Cat)];
    const size_t  Now  = Cell.Used.fetch_add(Bytes, std::memory_order_relaxed) + Bytes;
    updateMetadataPeak(Cell.Peak, Now);

    updateMetadataPeak(Budget.TotalPeak, Budget.TotalUsed.fetch_add(Bytes, std::memory_order_relaxed) + Bytes);
}

inline void MetadataBudget::accountDeallocation(const EMetadataCategory Cat, const size_t Bytes) noexcept {
    MetadataBudget &Budget = self();

    CategoryCell &Cell = Budget.Cells[static_cast<size_t>(Cat)];
    size_t        Prev = Cell.Used.load(std::memory_order_relaxed);
    while (Prev != 0 && !Cell.Used.compare_exchange_weak(
                            Prev,
                            Prev - std::min(Prev, Bytes), // 钳制到 0: 下溢说明插桩口径错误
                            std::memory_order_relaxed)) {
    }

    size_t TotalPrev = Budget.TotalUsed.load(std::memory_order_relaxed);
    while (TotalPrev != 0 && !Budget.TotalUsed.compare_exchange_weak(
                                 TotalPrev,
                                 TotalPrev - std::min(TotalPrev, Bytes),
                                 std::memory_order_relaxed)) {
    }
}

/**
 * @brief B2 修复: 原子预算预留 —— 先 fetch_add 占用配额, 超限即回滚并拒绝.
 * @note 替代原先"checkBudget(读) → accountAllocation(加)"的 check-then-act,
 *       消除 N 个并发 acquire 同时通过预检共同超额的问题; 峰值同步更新.
 * @return true 表示配额已预留成功(调用方成功后无需再 accountAllocation);
 *         失败时配额已回滚.
 */
inline bool MetadataBudget::reserveBudget(const EMetadataCategory Cat, const size_t Bytes) noexcept {
    CategoryCell &Cell = Cells[static_cast<size_t>(Cat)];
    const size_t  CategoryLimit = getLimit(Cat);
    const size_t  CatNow        = Cell.Used.fetch_add(Bytes, std::memory_order_relaxed);
    if (Bytes > CategoryLimit || CatNow > CategoryLimit - Bytes) {
        Cell.Used.fetch_sub(Bytes, std::memory_order_relaxed);
        RejectedCount.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    const size_t TotalLimit = getTotalLimit();
    const size_t TotalNow   = TotalUsed.fetch_add(Bytes, std::memory_order_relaxed);
    if (Bytes > TotalLimit || TotalNow > TotalLimit - Bytes) {
        TotalUsed.fetch_sub(Bytes, std::memory_order_relaxed);
        Cell.Used.fetch_sub(Bytes, std::memory_order_relaxed);
        RejectedCount.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    updateMetadataPeak(Cell.Peak, CatNow + Bytes);
    updateMetadataPeak(TotalPeak, TotalNow + Bytes);
    return true;
}

// ---------------- STL 适配器 ----------------

/**
 * @brief 元数据容器分配器: 把任意容器的节点/缓冲路由进 MetadataBudget.
 * @usage
 *     - std::vector<MemSpan*, MetadataAllocator<MemSpan*, EMetadataCategory::SpanPool> > Chunks;
 *     - 与 EngineAllocator 同为无状态全局分配器(is_always_equal), 容器跨实例
 *       move/swap 可窃取缓冲区; 分配失败以 bad_alloc 呈现(预算拒绝的传播语义).
 */
template<typename Ty, EMetadataCategory Category>
class MetadataAllocator {
public:
    using value_type = Ty;

    using is_always_equal = std::true_type;

    // libc++ 对带非类型模板参数的分配器不应用 CTAD 回退, 必须显式提供
    // rebind(容器节点/list 等 rebind 时使用); 类别 Category 保持不变.
    template<typename Other>
    struct rebind {
        using other = MetadataAllocator<Other, Category>;
    };

    constexpr MetadataAllocator() noexcept = default;

    template<typename Other>
    constexpr MetadataAllocator(const MetadataAllocator<Other, Category> &) noexcept {
    }

    [[nodiscard]] Ty *allocate(const size_t Count) {
        // 溢出防护: Count * sizeof(Ty) 回绕会导致少分配 + 越界写.
        if (Count > std::numeric_limits<size_t>::max() / sizeof(Ty)) [[unlikely]] {
            throwBadAllocException();
        }

        const size_t Bytes = (Count == 0 ? 1 : Count) * sizeof(Ty);
        void *       Ptr   = MetadataBudget::self().acquire(Category, Bytes, alignof(Ty));
        if (!Ptr) {
            throwBadAllocException();
        }
        return static_cast<Ty *>(Ptr);
    }

    void deallocate(Ty *Ptr, const size_t Count) noexcept {
        // 字节数与 acquire 记账口径一致(请求字节), 严格对称.
        MetadataBudget::self().release(Category, Ptr, (Count == 0 ? 1 : Count) * sizeof(Ty));
    }

    template<typename Other>
    [[nodiscard]] constexpr bool operator==(const MetadataAllocator<Other, Category> &) const noexcept {
        return true;
    }

    template<typename Other>
    [[nodiscard]] constexpr bool operator!=(const MetadataAllocator<Other, Category> &) const noexcept {
        return false;
    }
};

} // namespace pictor::infra::impl

#endif //PICTOR_METADATABUDGET_HPP
