//
// MemoryBench.hpp — 分配器内部计时/计数基准机制(自 MemoryVisibility.hpp 拆分).
//
// 独立成头是为了把 getTimestampNs 与 INFRA_MEM_BENCH_SCOPE 宏从重型观测/
// 跟踪代码中解耦: 页分配器/中央池/虚拟内存等内核头不再需要拉入 MemoryTracker
// 与 JSON 报告后端, 显著缩短编译依赖链.
//
// 全部机制默认编译为空操作(INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING=0),
// 仅离线基准构建开启.
//

#ifndef PICTOR_MEMORYBENCH_HPP
#define PICTOR_MEMORYBENCH_HPP

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>

#include <infra/common/Basic.hpp>
#include <infra/memory/detail/MemoryCommon.hpp>

#if INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING
#   define INFRA_MEM_BENCH_SCOPE(PointValue) ::pictor::infra::impl::MemoryBenchScope CoreMemBenchScope_##__LINE__(PointValue)
#   define INFRA_MEM_BENCH_SCOPE_SC(PointValue, SizeClassValue) \
    ::pictor::infra::impl::MemoryBenchScope CoreMemBenchScope_##__LINE__(PointValue, static_cast<std::uint16_t>(SizeClassValue))
#else
#   define INFRA_MEM_BENCH_SCOPE(PointValue) ((void)0)
#   define INFRA_MEM_BENCH_SCOPE_SC(PointValue, SizeClassValue) ((void)0)
#endif

namespace pictor::infra::impl{

inline constexpr size_t MemoryBenchThreadGroupBucketCount    = 64; // 线程分组统计桶数(按线程哈希分桶)
inline constexpr size_t MemoryBenchSizeClassGroupBucketCount = 64; // size-class 分组统计桶数(覆盖当前 56 个 class 并预留扩展)
inline constexpr size_t MemoryBenchPrintTopThreadGroups      = 4;  // 每个点位打印的线程分组 TopN(按调用次数)

[[nodiscard]] inline uint64_t getTimestampNs() noexcept {
    using clock_type = std::chrono::steady_clock;
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now().time_since_epoch()).
        count());
}

enum class EMemoryBenchPoint : uint8_t {
    EngineAllocate = 0,
    EngineDeallocate,
    QuarantineEnqueue,
    QuarantineDrain,
    QuarantineReleaseEntry,
    DedicatedCacheAcquireHit,
    DedicatedCacheAcquireMiss,
    DedicatedCacheRecycle,
    ThreadCacheAllocate,
    ThreadCacheDeallocate,
    ThreadCacheRefillDeferred,
    ThreadCacheSpillDeferred,
    ThreadCacheDrainDeferred,
    ThreadCacheTrimToBudget,
    CentralPoolFetchBatch,
    CentralPoolReturnBatch,
    CentralSpanRegisterPages,
    CentralSpanUnregisterPages,
    PageAllocatorAcquireSpan,
    PageAllocatorReleaseSpan,
    Count
};

#if INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING
struct MemoryBenchCounter {
    std::atomic<uint64_t> Calls   = 0;
    std::atomic<uint64_t> TotalNs = 0;
    std::atomic<uint64_t> MaxNs   = 0;
};

[[nodiscard]] inline std::array<MemoryBenchCounter, static_cast<size_t>(EMemoryBenchPoint::Count)> &
getMemoryBenchCounters() noexcept {
    static std::array<MemoryBenchCounter, static_cast<size_t>(EMemoryBenchPoint::Count)> Counters{};
    return Counters;
}

[[nodiscard]] inline std::array<
    std::array<MemoryBenchCounter, MemoryBenchThreadGroupBucketCount>,
    static_cast<size_t>(EMemoryBenchPoint::Count)> &
getMemoryBenchThreadGroupCounters() noexcept {
    static std::array<
        std::array<MemoryBenchCounter, MemoryBenchThreadGroupBucketCount>,
        static_cast<size_t>(EMemoryBenchPoint::Count)> Counters{};
    return Counters;
}

[[nodiscard]] inline std::array<
    std::array<MemoryBenchCounter, MemoryBenchSizeClassGroupBucketCount>,
    static_cast<size_t>(EMemoryBenchPoint::Count)> &
getMemoryBenchSizeClassGroupCounters() noexcept {
    static std::array<
        std::array<MemoryBenchCounter, MemoryBenchSizeClassGroupBucketCount>,
        static_cast<size_t>(EMemoryBenchPoint::Count)> Counters{};
    return Counters;
}

[[nodiscard]] inline size_t getMemoryBenchPointIndex(const EMemoryBenchPoint Point) noexcept {
    return static_cast<size_t>(Point);
}

[[nodiscard]] inline size_t getMemoryBenchThreadBucketForCurrentThread() noexcept {
    thread_local const size_t ThreadHash =
        static_cast<size_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return ThreadHash % MemoryBenchThreadGroupBucketCount;
}

inline void getMemoryBenchUpdateCounter(MemoryBenchCounter &Counter, const uint64_t ElapsedNs) noexcept {
    Counter.Calls.fetch_add(1, std::memory_order_relaxed);
    Counter.TotalNs.fetch_add(ElapsedNs, std::memory_order_relaxed);

    uint64_t Max = Counter.MaxNs.load(std::memory_order_relaxed);
    while (Max < ElapsedNs &&
           !Counter.MaxNs.compare_exchange_weak(Max, ElapsedNs, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
}

inline void getMemoryBenchPrintCounterLine(
    const char*    Prefix,
    const char*    Name,
    const uint64_t Calls,
    const uint64_t TotalNs,
    const uint64_t MaxNs) noexcept {
    if (Calls == 0) {
        return;
    }

    const double AvgNs   = static_cast<double>(TotalNs) / static_cast<double>(Calls);
    const double TotalMs = static_cast<double>(TotalNs) / 1000000.0;
    std::printf(
                "[MEM-BENCH] %s %-30s calls=%llu total_ms=%.3f avg_ns=%.1f max_ns=%llu\n",
                Prefix,
                Name,
                static_cast<unsigned long long>(Calls),
                TotalMs,
                AvgNs,
                static_cast<unsigned long long>(MaxNs));
}

[[nodiscard]] inline const char *getMemoryBenchPointName(const EMemoryBenchPoint Point) noexcept {
    switch (Point) {
        case EMemoryBenchPoint::EngineAllocate:
            return "engine.allocate";
        case EMemoryBenchPoint::EngineDeallocate:
            return "engine.deallocate";
        case EMemoryBenchPoint::QuarantineEnqueue:
            return "quarantine.enqueue";
        case EMemoryBenchPoint::QuarantineDrain:
            return "quarantine.drain";
        case EMemoryBenchPoint::QuarantineReleaseEntry:
            return "quarantine.release_entry";
        case EMemoryBenchPoint::DedicatedCacheAcquireHit:
            return "dedicated_cache.acquire_hit";
        case EMemoryBenchPoint::DedicatedCacheAcquireMiss:
            return "dedicated_cache.acquire_miss";
        case EMemoryBenchPoint::DedicatedCacheRecycle:
            return "dedicated_cache.recycle";
        case EMemoryBenchPoint::ThreadCacheAllocate:
            return "thread_cache.allocate";
        case EMemoryBenchPoint::ThreadCacheDeallocate:
            return "thread_cache.deallocate";
        case EMemoryBenchPoint::ThreadCacheRefillDeferred:
            return "thread_cache.refill_deferred";
        case EMemoryBenchPoint::ThreadCacheSpillDeferred:
            return "thread_cache.spill_deferred";
        case EMemoryBenchPoint::ThreadCacheDrainDeferred:
            return "thread_cache.drain_deferred";
        case EMemoryBenchPoint::ThreadCacheTrimToBudget:
            return "thread_cache.trim_to_budget";
        case EMemoryBenchPoint::CentralPoolFetchBatch:
            return "central_pool.fetch_batch";
        case EMemoryBenchPoint::CentralPoolReturnBatch:
            return "central_pool.return_batch";
        case EMemoryBenchPoint::CentralSpanRegisterPages:
            return "central_pool.register_span_pages";
        case EMemoryBenchPoint::CentralSpanUnregisterPages:
            return "central_pool.unregister_span_pages";
        case EMemoryBenchPoint::PageAllocatorAcquireSpan:
            return "page_allocator.acquire_span";
        case EMemoryBenchPoint::PageAllocatorReleaseSpan:
            return "page_allocator.release_span";
        default:
            return "unknown";
    }
}

inline void memoryBenchPrintSummary() noexcept {
    static std::mutex            PrintMutex;
    std::unique_lock<std::mutex> Lock(PrintMutex, std::try_to_lock);
    if (!Lock.owns_lock()) {
        return;
    }

    auto &Counters          = getMemoryBenchCounters();
    auto &ThreadCounters    = getMemoryBenchThreadGroupCounters();
    auto &SizeClassCounters = getMemoryBenchSizeClassGroupCounters();
    std::printf("[MEM-BENCH] -------- allocator timing summary --------\n");
    for (size_t I = 0; I < Counters.size(); ++I) {
        const uint64_t Calls = Counters[I].Calls.load(std::memory_order_relaxed);
        if (Calls == 0) {
            continue;
        }

        const uint64_t TotalNs = Counters[I].TotalNs.load(std::memory_order_relaxed);
        const uint64_t MaxNs   = Counters[I].MaxNs.load(std::memory_order_relaxed);
        getMemoryBenchPrintCounterLine(
                                    "[all]",
                                    getMemoryBenchPointName(static_cast<EMemoryBenchPoint>(I)),
                                    Calls,
                                    TotalNs,
                                    MaxNs);

        std::array<size_t, MemoryBenchPrintTopThreadGroups> TopThreadBuckets{};
        TopThreadBuckets.fill(std::numeric_limits<size_t>::max());
        for (size_t Rank = 0; Rank < TopThreadBuckets.size(); ++Rank) {
            size_t   BestBucket = std::numeric_limits<size_t>::max();
            uint64_t BestCalls  = 0;
            for (size_t Bucket = 0; Bucket < MemoryBenchThreadGroupBucketCount; ++Bucket) {
                bool AlreadySelected = false;
                for (size_t Prev = 0; Prev < Rank; ++Prev) {
                    if (TopThreadBuckets[Prev] == Bucket) {
                        AlreadySelected = true;
                        break;
                    }
                }

                if (AlreadySelected) {
                    continue;
                }

                const uint64_t BucketCalls =
                    ThreadCounters[I][Bucket].Calls.load(std::memory_order_relaxed);
                if (BucketCalls > BestCalls) {
                    BestCalls  = BucketCalls;
                    BestBucket = Bucket;
                }
            }

            if (BestBucket == std::numeric_limits<size_t>::max() || BestCalls == 0) {
                break;
            }

            TopThreadBuckets[Rank]      = BestBucket;
            const auto &   Counter      = ThreadCounters[I][BestBucket];
            const uint64_t GroupCalls   = Counter.Calls.load(std::memory_order_relaxed);
            const uint64_t GroupTotalNs = Counter.TotalNs.load(std::memory_order_relaxed);
            const uint64_t GroupMaxNs   = Counter.MaxNs.load(std::memory_order_relaxed);
            const double   GroupAvgNs   = static_cast<double>(GroupTotalNs) / static_cast<double>(GroupCalls);
            std::printf(
                        "[MEM-BENCH] [thread-bucket] %-30s bucket=%llu calls=%llu total_ms=%.3f avg_ns=%.1f max_ns=%llu\n",
                        getMemoryBenchPointName(static_cast<EMemoryBenchPoint>(I)),
                        static_cast<unsigned long long>(BestBucket),
                        static_cast<unsigned long long>(GroupCalls),
                        static_cast<double>(GroupTotalNs) / 1000000.0,
                        GroupAvgNs,
                        static_cast<unsigned long long>(GroupMaxNs));
        }

        for (size_t SizeClass = 0; SizeClass < MemoryBenchSizeClassGroupBucketCount; ++SizeClass) {
            const auto &   Counter    = SizeClassCounters[I][SizeClass];
            const uint64_t GroupCalls = Counter.Calls.load(std::memory_order_relaxed);
            if (GroupCalls == 0) {
                continue;
            }

            const uint64_t GroupTotalNs = Counter.TotalNs.load(std::memory_order_relaxed);
            const uint64_t GroupMaxNs   = Counter.MaxNs.load(std::memory_order_relaxed);
            const double   GroupAvgNs   = static_cast<double>(GroupTotalNs) / static_cast<double>(GroupCalls);
            std::printf(
                        "[MEM-BENCH] [size-class] %-30s class=%llu calls=%llu total_ms=%.3f avg_ns=%.1f max_ns=%llu\n",
                        getMemoryBenchPointName(static_cast<EMemoryBenchPoint>(I)),
                        static_cast<unsigned long long>(SizeClass),
                        static_cast<unsigned long long>(GroupCalls),
                        static_cast<double>(GroupTotalNs) / 1000000.0,
                        GroupAvgNs,
                        static_cast<unsigned long long>(GroupMaxNs));
        }
    }
    std::fflush(stdout);
}

inline void getMemoryBenchRecord(
    const EMemoryBenchPoint Point,
    const uint64_t         ElapsedNs,
    const std::uint16_t    SizeClass = InvalidSizeClass) noexcept {
    auto &       Counters          = getMemoryBenchCounters();
    auto &       ThreadCounters    = getMemoryBenchThreadGroupCounters();
    auto &       SizeClassCounters = getMemoryBenchSizeClassGroupCounters();
    const size_t PointIndex        = getMemoryBenchPointIndex(Point);

    getMemoryBenchUpdateCounter(Counters[PointIndex], ElapsedNs);
    getMemoryBenchUpdateCounter(ThreadCounters[PointIndex][getMemoryBenchThreadBucketForCurrentThread()], ElapsedNs);
    if (SizeClass < MemoryBenchSizeClassGroupBucketCount) {
        getMemoryBenchUpdateCounter(SizeClassCounters[PointIndex][SizeClass], ElapsedNs);
    }

    // 摘要不在此打印：周期性打印会在随机分配线程上造成毫秒级卡顿,
    // 且干扰多线程测量.改由 getMemoryBenchPrintSummary() 显式调用
    // (线程退出 onThreadExit / 测试结束).
}

class MemoryBenchScope {
public:
    explicit MemoryBenchScope(
        const EMemoryBenchPoint Point,
        const std::uint16_t    SizeClass = InvalidSizeClass) noexcept
        : Point(Point),
          SizeClass(SizeClass),
          StartNs(getTimestampNs()) {
    }

    ~MemoryBenchScope() noexcept {
        getMemoryBenchRecord(Point, getTimestampNs() - StartNs, SizeClass);
    }

private:
    EMemoryBenchPoint Point;
    std::uint16_t    SizeClass = InvalidSizeClass;
    uint64_t         StartNs   = 0;
};
#else
class MemoryBenchScope {
public:
    constexpr explicit MemoryBenchScope(
        const EMemoryBenchPoint,
        const std::uint16_t = InvalidSizeClass) noexcept {
    }
};

inline void memoryBenchPrintSummary() noexcept {
}
#endif
} // namespace pictor::infra::impl

#endif //PICTOR_MEMORYBENCH_HPP
