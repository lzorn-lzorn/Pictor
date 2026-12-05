#ifndef INFRA_PAGEALLOCATOR_H
#define INFRA_PAGEALLOCATOR_H


#include <infra/memory/detail/MemoryCommon.hpp>
#include <infra/memory/detail/VirtualMemory.hpp>
#include <infra/memory/detail/MetadataBudget.hpp>
#include <infra/memory/detail/RadixTreeMap.hpp>

namespace pictor::infra::impl{
/**
 * @brief 页分配器：从 VirtualMemory 切出连续的 PageSpan，并按线程哈希分片。
 * @note 每个 shard 独立维护 Region 链表, RegionIndex 与 FreeSpanCache，降低页级竞争。
 */
class PageAllocator {
    static constexpr size_t   MaxShardCount      = PageAllocatorMaxShardCount;
    static constexpr uint32_t DecommitSampleMask = PageAllocatorDecommitSampleMask;

    /**
     * @notice: 一个 VirtualRegion 的分配控制块(control block), 其负责将这块地址空间怎么按页切
     * 的全部可变状态(bump 游标 + 空闲页集合), 身份, 外借计数器和元数据预算句柄打包成一个对象
     */
    struct RegionCursor {
        VirtualRegion       Region;
        uint64_t            RegionId         = 0;
        size_t              ReservedPages    = 0;
        size_t              NextPage         = 0;
        RegionCursor*       Next             = nullptr;
        std::atomic<size_t> OutstandingSpans = 0; // 当前外借的 span 数
        MetadataChunk       CursorMemory     = {};
        // 该 region 内空闲 span 集合, 按偏移升序; 释放时与相邻空闲 span 合并(coalesce). 获取时对更大 span 做头部拆分 (split)
        std::vector<PageSpan, MetadataAllocator<PageSpan, EMetadataCategory::RegionCursor>> FreeSpans;
    };

    // RadixTreeMap 配置：L0=8,L1=8,L2=8 -> 24 位键空间(1600w)
    // 池容量：每 shard 最多 ~16 个 L1 节点, 32 个 L2 节点
    using RegionIndexType = RadixTreeMap<std::uint64_t, RegionCursor *, 0, 8, 8, 8, 16, 32>;

    /**
     * @notice: Shard 是 PageAllocator 全局状态的一份独立副本, 即将 同一个逻辑分配器的可竞争状态
     * (例如: region 链, 空闲 span, 索引, bump 缓存, 采样计数器) 按线程哈希切成 N 份,每份自带一
     * 把锁,线程各用各的, 从而把页级分配/释放的锁竞争降到约 1/N
     */
    struct Shard {
        SpinLock        Mutex;
        RegionCursor*   RegionsHead = nullptr;
        RegionIndexType RegionIndex;
        uint64_t        NextRegionId    = 1;
        uint32_t        DecommitCounter = 0;
        RegionCursor*   LastBumpCursor = nullptr;
    };

public:
    struct RegionIndexPoolStats {
        size_t SkippedShards              = 0;
        size_t RegionCount                = 0;
        size_t EntryCount                 = 0;
        size_t Level1NodesUsed            = 0;
        size_t Level1NodesCapacity        = 0;
        size_t Level2NodesUsed            = 0;
        size_t Level2NodesCapacity        = 0;
        double Level1UsageRatio           = 0.0;
        double Level2UsageRatio           = 0.0;
        size_t PoolExhaustionWarningCount = 0;
    };

    explicit PageAllocator(const AllocatorConfig &InConfig);

    ~PageAllocator();

    PageAllocator(const PageAllocator &) = delete;

    PageAllocator &operator=(const PageAllocator &) = delete;

    [[nodiscard]] size_t getPageSize() const noexcept {
        return PageSize;
    }

    /**
     * @brief 读取 RegionIndex 对象池的容量/用量统计。
     * @return RegionIndexPoolStats 各 shard 聚合后的池状态
     */
    [[nodiscard]] RegionIndexPoolStats getRegionIndexPoolStats();

    /**
     * @brief 获取一块连续的 PageCount 页 span。
     * @param PageCount 请求页数（>0）
     * @return 有效的 PageSpan；失败返回无效 span（isValid()==false）
     */
    [[nodiscard]] PageSpan acquireSpan(size_t PageCount);

    /**
     * @brief 归还 span（进入 FreeSpanCache，懒提交下按采样 decommit）。
     * @param Span 之前由 acquireSpan 返回的 span.
     * @note 属主 region 经 Span.OwnerRegion 直连(由 acquireSpan 写入),
     *       不再依赖 RegionIndex 反查: 索引容量耗尽时页分配仍可正常工作.
     *       本函数 noexcept: 空闲集合插入失败(arena 耗尽)时降级为
     *       decommit + 放弃合并, 绝不穿透分配器 noexcept 释放链.
     * @return void
     */
    void releaseSpan(PageSpan const& Span) noexcept;

private:
    [[nodiscard]] static double toUsageRatio(size_t Used, size_t Capacity) noexcept;

    [[nodiscard]] static size_t determineShardCount() noexcept;

    [[nodiscard]] size_t decommitThresholdBytes() const noexcept;

    [[nodiscard]] size_t selectShardIndex() const noexcept;

    [[nodiscard]] Shard &getShardForCurrentThread() const noexcept {
        return Shards[selectShardIndex()];
    }

    [[nodiscard]] Shard &getShard(uint64_t RegionId) const noexcept;

    // 在空闲 span 集合中找首个满足页数的 span, 若更大则头部拆分; 返回属主 cursor。
    [[nodiscard]] static bool tryPopFreeSpanLocked(Shard &       ShardState,
                                                   size_t        PageCount,
                                                   RegionCursor*&OutCursor,
                                                   PageSpan &    OutSpan);

    // 把 span 插入属主 region 的空闲集合, 并与前后相邻空闲 span 合并。
    static void insertFreeSpanLocked(RegionCursor &Cursor, const PageSpan &Span);

    // P4: 满足回收条件时把 region 从 shard 摘除(链表/索引/游标缓存), 返回待
    // 回收游标; 不满足时返回 nullptr. 调用方须持有 shard 锁, 且 VM 释放/游标
    // 析构由调用方在锁外完成.
    [[nodiscard]] RegionCursor *detachRegionLocked(Shard &ShardState, RegionCursor *Cursor) noexcept;

    AllocatorConfig Config;
    size_t          PageSize         = 0;
    size_t          ActiveShardCount = 0;
    Shard*          Shards           = nullptr;
    MetadataChunk   ShardsMemory     = {};  // Shard[] 数组的元数据预算句柄(析构时归还)
};
};


#endif //INFRA_PAGEALLOCATOR_H
