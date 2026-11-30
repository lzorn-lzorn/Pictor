//
// Created by Lzorn on 2026/9/24.
//

#ifndef INFRA__CENTRALPOOL_H
#define INFRA__CENTRALPOOL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <infra/memory/detail/MemoryCommon.hpp>
#include <infra/memory/detail/MemSpan.hpp>
#include <infra/memory/detail/PageTable.hpp>
#include <infra/memory/detail/VirtualMemory.hpp>
#include <infra/memory/detail/PageAllocator.hpp>

namespace infra::mem
{
inline constexpr std::array<uint32_t, 56> SizeClasses = {
    8, 16, 24, 32, 40, 48, 56, 64,
    80, 96, 112, 128, 160, 192, 224, 256,
    320, 384, 448, 512, 640, 768, 896, 1024,
    1280, 1536, 1792, 2048, 2560, 3072, 3584, 4096,
    5120, 6144, 7168, 8192, 10240, 12288, 14336, 16384,
    20480, 24576, 28672, 32768, 40960, 49152, 57344, 65536,
    81920, 98304, 114688, 131072, 163840, 196608, 229376, 262144
};
inline constexpr size_t NumSizeClasses     = SizeClasses.size();
inline constexpr size_t MaxSmallAllocation = SizeClasses.back();
inline constexpr size_t ClassQuantum       = 8;

// @note: 小对象块统一按 16 字节对齐(而非平台相关的 alignof(std::max_align_t)):
//        MSVC 上 max_align_t 仅为 8 字节, 若沿用会让所有 16 对齐的常见请求
//        落入 dedicated 慢路径(每次 VirtualAlloc + 分片锁), 多线程分配
//        吞吐显著下降. 统一 16 字节后 align<=16 的请求在所有平台都走
//        ThreadCache 快路径; 仅 24/40/56 三个 size-class 产生少量内碎片.
inline constexpr size_t SmallBlockAlignment = 16;

static_assert((ClassQuantum & (ClassQuantum - 1)) == 0, "ClassQuantum must be power-of-two");

inline constexpr size_t ClassQuantumShift = []
{
    size_t Shift = 0;
    size_t Value = ClassQuantum;
    while (Value > 1)
    {
        Value >>= 1;
        ++Shift;
    }
    return Shift;
}();

inline constexpr size_t CentralPoolBucketMaxShardCount           = 64;  // 中央池每个 size-class 的最大分片数(按硬件并发自适应，不超过该上限).
inline constexpr size_t CentralPoolMaxReturnBatchGroups          = 8;   // returnBatch 批处理分组上限，避免热路径动态分配.
inline constexpr size_t CentralPoolMaxRetainedEmptySpansPerClass = 2;   // 每个分片至少保留的空 span 数(按 span 字节数自适应上调，见 trimEmptySpansLocked).
inline constexpr size_t CentralPoolEmptySpanRetainTargetBytes    = 4u * 1024u * 1024u; // 空 span 保留目标: 每分片约保留 4MB 量级的空 span.
inline constexpr size_t CentralPoolSpanPoolChunkSize             = 256; // span 元数据对象池每次扩容块大小.
inline constexpr size_t CentralPoolMinShardCount                 = 8;   // 中央池分片数的最小值.
inline constexpr size_t CentralPoolShardScale                    = 2;   // 中央池分片数相对硬件线程数的缩放倍数.

inline constexpr size_t ClassLookupCount               = (MaxSmallAllocation / ClassQuantum) + 1;
inline constexpr size_t MaxRetainedEmptySpansPerClass  = CentralPoolMaxRetainedEmptySpansPerClass;
inline constexpr size_t MaxReturnBatchGroups           = CentralPoolMaxReturnBatchGroups;

// @note: buildSizeClassLookup 必须是 constexpr(常量初始化): 该 inline 数组
//        被多个 TU 共享, 若为动态初始化, 静态初始化阶段(测试注册器、全局
//        new 覆盖下的一切静态期分配)可能先于初始化器运行而读到全零表,
//        使所有 size 都落入 class 0(16B 块), 造成大规模越界写与 freelist
//        破坏. 常量初始化使表在加载期即就绪, 无初始化顺序问题.
//        实现为单遍扫描(class_index 单调推进), 总步数 ~NumSizeClasses +
//        ClassLookupCount, 远低于编译器默认 constexpr 求值步数上限.
inline constexpr std::array<uint16_t, ClassLookupCount> buildSizeClassLookup() {
    std::array<uint16_t, ClassLookupCount> lookup{};

    uint16_t class_index = 0;
    for (size_t Bucket = 0; Bucket < lookup.size(); ++Bucket) {
        const size_t Size = Bucket * ClassQuantum;

        while (class_index + 1 < NumSizeClasses && SizeClasses[class_index] < Size) {
            ++class_index;
        }

        lookup[Bucket] = class_index;
    }

    return lookup;
}

inline constexpr std::array<uint16_t, ClassLookupCount> SizeClassLookup = buildSizeClassLookup();

[[nodiscard]] inline uint16_t sizeToClassIndex(const size_t Size) noexcept {
    if (Size == 0 || Size > MaxSmallAllocation) [[unlikely]] {
        return InvalidSizeClass;
    }

    const size_t Bucket = (Size + ClassQuantum - 1) >> ClassQuantumShift;
    return SizeClassLookup[Bucket];
}

[[nodiscard]] inline size_t classIndexToSize(const uint16_t ClassIndex) noexcept {
    if (ClassIndex >= NumSizeClasses) [[unlikely]] {
        return 0;
    }

    return alignup(static_cast<size_t>(SizeClasses[ClassIndex]), SmallBlockAlignment);
}

struct SizeClass {
    uint32_t BlockSize     = 0;
    uint16_t BlocksPerSpan = 0;
    uint16_t PagesPerSpan  = 0;
};

class CentralPool {
public:
    struct PageToSpanPoolStats {
        size_t EntryCount               = 0;
        size_t SpanObjectsAllocated     = 0;
        size_t SpanObjectsInUse         = 0;
        double SpanObjectPoolUsageRatio = 0.0;
    };

    explicit CentralPool(PageAllocator &);

    CentralPool(const CentralPool &) = delete;

    CentralPool &operator=(const CentralPool &) = delete;

    /**
     * @brief 从某个 Size class 取一批 Block 到线程本地缓存.
     * @param
     *     - SizeClassIndex  uint16_t  目标 Size-class 索引.
     *     - OutBlocks       void**    调用方提供的输出 Block 数组.
     *     - MaxBlocks       uint32_t  要获取的最大 Block 数量.
     * @usage
     *     - 在 ThreadCache 未命中时调用，以摊薄同步开销.
     * @return
     *     - uint32_t  返回的 Block 数量.
     */
    [[nodiscard]] uint32_t fetchBatch(uint16_t  SizeClassIndex,
                                      void**    OutBlocks,
                                      uint32_t  MaxBlocks,
                                      MemSpan** OutSpanHint = nullptr);

    /**
     * @brief 将一条链式 Block 批归还给某个中央 Size class.
     * @param
     *     - SizeClassIndex  uint16_t  目标 Size-class 索引.
     *     - Head            void*     侵入式单链表头指针.
     *     - Count           uint32_t  链中 Block 的数量.
     * @usage
     *     - 当本地 freelist 超过目标容量时由 ThreadCache 调用.
     * @return
     *     - void
     */
    void returnBatch(uint16_t SizeClassIndex, void* Head, uint32_t Count, MemSpan* InitialHint = nullptr);

    /**
     * @brief 小对象指针反查结果：从页映射推导真实 span 与 size class.
     * @note 用于释放路径不信任调用方 size 的校验/纠正；
     *       指针必须仍属于某个存活 span(块未被释放)，否则 Valid=false.
     */
    struct BlockProbe {
        bool          Valid          = false;
        std::uint16_t SizeClassIndex = InvalidSizeClass;
        std::uint32_t BlockSize      = 0;
        std::byte*    RawPtr         = nullptr;
        std::size_t   UserOffset     = 0;
    };

    /**
     * @brief 通过页映射反查指针所属 span，返回真实 size class 与块地址.
     * @usage
     *     - 释放路径校验/纠正调用方传入的 size.
     * @return
     *     - BlockProbe  Valid=false 表示指针不属于任何存活小对象 span.
     */
    [[nodiscard]] BlockProbe probeBlock(const void* Ptr) const noexcept;

    /**
     * @brief 读取不可变的 Size-class 元数据.
     * @param
     *     - ClassIndex  uint16_t  Size-class 索引.
     * @usage
     *     - 由 ThreadCache 与分配器布局阶段使用.
     * @return
     *     - SizeClass  该类的元数据，或零初始化的回退值.
     */
    [[nodiscard]] SizeClass getSizeClassInfo(const uint16_t ClassIndex) const noexcept {
        return ClassIndex < NumSizeClasses ? Classes[ClassIndex] : SizeClass{};
    }

    [[nodiscard]] PageToSpanPoolStats getPageToSpanPoolStats();

private:
    static constexpr size_t SpanPoolChunkSize = CentralPoolSpanPoolChunkSize;

    struct SizeClassBucketShard {
        SpinLock Lock;
        MemSpan* PartialSpans   = nullptr;
        MemSpan* EmptySpans     = nullptr;
        size_t   EmptySpanCount = 0;
    };

    struct SizeClassBucket {
        std::array<SizeClassBucketShard, CentralPoolBucketMaxShardCount> Shards{};
    };

    // 页基址 -> MemSpan* 映射: 两级页表(PageToSpanTable), 查找/注册均为无锁
    // 原子操作, 替代原先 64 分片 RwSpinLock + unordered_map(多线程释放路径
    // 每个块一次 shared_lock 锁申请/解锁曾是中央池的主要锁竞争来源).

    [[nodiscard]] static size_t determineBucketShardCount() noexcept;

    [[nodiscard]] size_t getThreadShardIndex() const noexcept {
        thread_local const size_t Hash =
            std::hash<std::thread::id>{}(std::this_thread::get_id());
        return Hash % ActiveBucketShardCount;
    }

    [[nodiscard]] size_t normalizeShardIndex(const uint16_t ShardIndex) const noexcept {
        return static_cast<size_t>(ShardIndex) % ActiveBucketShardCount;
    }

    [[nodiscard]] static double toUsageRatio(size_t used, size_t capacity) noexcept;

    [[nodiscard]] static SizeClass buildSizeClass(size_t PageSize, uint32_t BlockSize) noexcept;

    // 在锁外创建并注册一个 span(页获取 + 元数据 + 页映射注册)，不挂任何列表.
    [[nodiscard]] MemSpan *createSpanForClass(uint16_t ClassIndex, uint16_t ShardIndex);

    [[nodiscard]] MemSpan *acquireSpanObject(uint16_t ClassIndex);

    [[nodiscard]] bool growSpanPoolLocked();

    [[nodiscard]] bool registerSpanPages(MemSpan &InSpan);

    [[nodiscard]] MemSpan *findSpanSnapshot(void* Ptr) const;

    [[nodiscard]] static bool isBlockInSpan(const MemSpan &InSpan, const void* Ptr) noexcept;

    [[nodiscard]] MemSpan *findSpanHinted(void* Ptr, MemSpan* Hint, uint16_t ExpectedSizeClass) const;

    // 跨 shard 偷块：本线程 shard 无 span 时从兄弟 shard 的 partial span 取块,
    // 避免为每个 (class, shard) 组合重复开 span.
    [[nodiscard]] uint32_t stealBlocks(
        uint16_t SizeClassIndex,
        size_t   OwnShardIndex,
        void**   OutBlocks,
        uint32_t MaxBlocks,
        MemSpan*&OutSpan);

    // 在锁内收集超限空 span(标记 released)，返回待回收链表; 锁外完成
    // 页映射反注册与页归还, 避免自旋锁内做 syscall.
    // SpanBytes 用于按字节自适应空 span 保留数量(小 span 多留、大 span 少留).
    MemSpan *trimEmptySpansLocked(SizeClassBucketShard &Shard, size_t SpanBytes, MemSpan* DeferredHead);

    void releaseDeferredSpans(MemSpan* Head);

    void releaseSpanObject(MemSpan* InSpan);

    void unregisterSpanPages(const MemSpan &InSpan);

    void applyReturnedBatchLocked(SizeClassBucketShard &Shard,
                                  MemSpan &             InSpan,
                                  void*                 BatchHead,
                                  void*                 BatchTail,
                                  uint32_t              BatchCount);

    static void insertSpan(MemSpan*&Head, MemSpan* InSpan);

    static void removeSpan(MemSpan*&Head, MemSpan* InSpan);

    [[nodiscard]] static uint32_t popBlocksFromSpan(MemSpan &SpanObj, void** OutBlocks, uint32_t MaxBlocks) noexcept;

    PageAllocator* PageAllocator          = nullptr;
    size_t         PageSize               = 0;
    size_t         ActiveBucketShardCount = 8;

    std::array<SizeClass, NumSizeClasses>       Classes = {};
    std::array<SizeClassBucket, NumSizeClasses> Buckets = {};

    // 两级页表: 页 -> span 无锁映射(替代原分片哈希页映射).
    PageToSpanTable PageTable;

    std::mutex                                         SpanStorageMutex;
    std::atomic<MemSpan *>                             SpanFreeList           = nullptr;
    std::atomic<size_t>                                SpanPoolAllocatedCount = 0;
    std::atomic<size_t>                                SpanPoolFreeCount      = 0;
    std::array<std::atomic<MemSpan *>, NumSizeClasses> SpanClassFreeLists     = {};
    // chunk 来自 BootstrapArena(单调内存), 不 delete; 向量本身也用
    // BootstrapAllocator, 避免全局 new 被替换后 push_back 自递归.
    std::vector<MemSpan *, BootstrapAllocator<MemSpan *> > SpanPoolChunks;

    // span 对象延迟复用环(见 releaseSpanObject): 释放的 span 元数据先进环,
    // 环满时最老的才回到空闲池. 关闭"读者已从页表读到 span 指针、但 span
    // 已被 release/reset/复用"的 ABA 窗口(双重释放场景), 复用至少延迟
    // SpanRetirementRingCapacity 次回收周期. 环内 span 字段保持有效
    // (SizeClassIndex 供回池路由), 只在 acquire 时 reset.
    static constexpr size_t SpanRetirementRingCapacity = 128;
    std::array<MemSpan *, SpanRetirementRingCapacity> SpanRetirementRing = {};
    size_t                                            SpanRetirementHead = 0; // 仅在 SpanStorageMutex 内读写
};

} // namespace infra::mem


#endif //INFRA__CENTRALPOOL_H
