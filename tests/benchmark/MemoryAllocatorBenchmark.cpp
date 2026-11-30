// MemoryAllocatorBenchmark.cpp — AllocatorFacade vs malloc vs new/calloc 的
// 分配/释放性能对比（单线程 + 8 线程）。
//
// 公平性设计:
//   * 三种实现执行完全相同的语义工作负载(同一批尺寸/触页模式),
//     每个计时调用都做固定数量的 alloc/free 对, 报表按"每对"折算 ns/op;
//   * 每个块都会写入首/末字节, 保证分配确实提交且三种实现触页成本一致;
//   * 基准线: impl 名以 "std." 开头(malloc/calloc) => 比值 = 1.00x,
//     比值 < 1.00x 表示快于基准;
//   * 多线程场景每调用启动 8 个线程(线程创建成本三方均摊), 线程内各自
//     独立分配/释放, 结束后 allocator 侧调用 onThreadExit() 回收线程缓存.
//
// 场景:
//   reuse.*    缓存复用循环: 常驻池内 1024 块每调用 free+alloc 一遍,
//              测量双方缓存均已预热的稳态单对成本(经典分配器微基准);
//   burst.*    帧式突发: 每调用新分配 Batch 块、触页、释放, allocator 侧
//              帧尾冲刷线程缓存(模拟帧边界; malloc 堆自行懒回收);
//   churn.1m   1MB 大块分配/释放对(allocator 走 dedicated: reserve+commit/
//              release, 与 malloc 的大块 VirtualAlloc 路径对比);
//   zero.64b   64B 零填充分配(allocator vs calloc);
//   *.mt.*     同工作负载 × 8 线程.
//

#include "benchmark/BenchmarkCommon.hpp"

#include <infra/memory/MemoryAllocator.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <thread>
#include <vector>

namespace
{
    using namespace infra;

    // ---- 单线程 reuse: 常驻池大小 ----
    constexpr std::size_t ReusePool = 1024;

    // ---- 单线程 burst: 每调用分配对数 ----
    constexpr std::size_t BurstCount = 4096;
    constexpr std::size_t Burst1k    = 4096;
    constexpr std::size_t Burst4k    = 1024;
    constexpr std::size_t Burst64k   = 256;

    // ---- 1MB dedicated churn ----
    constexpr std::size_t Batch1m = 256;

    // ---- 多线程: 8 线程 ----
    constexpr std::size_t MtThreads       = 8;
    constexpr std::size_t MtReusePerThread = 256;
    constexpr std::size_t MtBurstPerThread = 1024;
    constexpr std::size_t MtBig            = 128;

    // ---- 多线程中尺寸(4KB/64KB 类, 主要压力在中央池与页表) ----
    constexpr std::size_t MtReuse4kPerThread  = 256; // 每线程 1MB
    constexpr std::size_t MtBurst4kPerThread  = 512; // 每线程 2MB
    constexpr std::size_t MtReuse64kPerThread = 64;  // 每线程 4MB
    constexpr std::size_t MtBurst64kPerThread = 64;

    volatile std::uint64_t GSink = 0; // 防死代码消除

    inline void touch(void* Ptr, std::size_t Bytes)
    {
        *static_cast<volatile unsigned char*>(Ptr) = 0x5A;
        if (Bytes >= 8)
        {
            *reinterpret_cast<volatile std::uint64_t*>(
                static_cast<char*>(Ptr) + Bytes - 8) = 0x5A;
        }
    }

    // ------------------------------------------------------------ reuse 池

    template<std::size_t N>
    struct PtrPool
    {
        void* Slots[N] = {};
    };

    struct MixedSlot
    {
        void*       Ptr  = nullptr;
        std::size_t Size = 0;
    };

    template<std::size_t N>
    struct MixedPool
    {
        MixedSlot Slots[N] = {};
    };

    static PtrPool<ReusePool> GAlloc64, GMalloc64, GNew64;
    static PtrPool<ReusePool> GAlloc1k, GMalloc1k, GNew1k;
    static PtrPool<ReusePool> GAlloc4k, GMalloc4k, GNew4k;
    static PtrPool<ReusePool> GAlloc64k, GMalloc64k, GNew64k;

    static PtrPool<MtThreads * MtReusePerThread> GAllocMt64, GMallocMt64, GNewMt64;
    static PtrPool<MtThreads * MtReuse4kPerThread> GAllocMt4k, GMallocMt4k, GNewMt4k;
    static PtrPool<MtThreads * MtReuse64kPerThread> GAllocMt64k, GMallocMt64k, GNewMt64k;

    template<std::size_t N, typename AllocFn, typename FreeFn>
    void reuseLoop(PtrPool<N>& Pool, std::size_t Bytes, AllocFn Alloc, FreeFn Free)
    {
        for (std::size_t I = 0; I < N; ++I)
        {
            if (Pool.Slots[I])
            {
                Free(Pool.Slots[I]);
            }
            Pool.Slots[I] = Alloc();
            touch(Pool.Slots[I], Bytes);
        }
    }

    // ------------------------------------------------------------ burst

    template<typename AllocFn, typename FreeFn, typename FlushFn>
    void burstLoop(std::size_t Count, std::size_t Bytes, AllocFn Alloc, FreeFn Free, FlushFn Flush)
    {
        void* Blocks[BurstCount];
        for (std::size_t I = 0; I < Count; ++I)
        {
            Blocks[I] = Alloc();
            touch(Blocks[I], Bytes);
        }
        for (std::size_t I = 0; I < Count; ++I)
        {
            Free(Blocks[I]);
        }
        Flush();
    }

    // ------------------------------------------------------------ 多线程

    template<typename BodyFn>
    void mtRun(BodyFn Body)
    {
        std::vector<std::thread> Threads;
        Threads.reserve(MtThreads);
        for (std::size_t T = 0; T < MtThreads; ++T)
        {
            Threads.emplace_back(Body, T);
        }
        for (std::thread& Thread : Threads)
        {
            Thread.join();
        }
    }

    // ============================ 单线程 reuse ============================

    void bmAllocReuse64() { reuseLoop(GAlloc64, 64, [] { return AllocatorFacade::allocate(64, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 64, 16); }); }
    void bmMallocReuse64() { reuseLoop(GMalloc64, 64, [] { return std::malloc(64); }, [](void* P) { std::free(P); }); }
    void bmNewReuse64() { reuseLoop(GNew64, 64, [] { return ::operator new(64); }, [](void* P) { ::operator delete(P); }); }

    void bmAllocReuse1k() { reuseLoop(GAlloc1k, 1024, [] { return AllocatorFacade::allocate(1024, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 1024, 16); }); }
    void bmMallocReuse1k() { reuseLoop(GMalloc1k, 1024, [] { return std::malloc(1024); }, [](void* P) { std::free(P); }); }
    void bmNewReuse1k() { reuseLoop(GNew1k, 1024, [] { return ::operator new(1024); }, [](void* P) { ::operator delete(P); }); }

    void bmAllocReuse4k() { reuseLoop(GAlloc4k, 4096, [] { return AllocatorFacade::allocate(4096, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 4096, 16); }); }
    void bmMallocReuse4k() { reuseLoop(GMalloc4k, 4096, [] { return std::malloc(4096); }, [](void* P) { std::free(P); }); }
    void bmNewReuse4k() { reuseLoop(GNew4k, 4096, [] { return ::operator new(4096); }, [](void* P) { ::operator delete(P); }); }

    void bmAllocReuse64k() { reuseLoop(GAlloc64k, 65536, [] { return AllocatorFacade::allocate(65536, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 65536, 16); }); }
    void bmMallocReuse64k() { reuseLoop(GMalloc64k, 65536, [] { return std::malloc(65536); }, [](void* P) { std::free(P); }); }
    void bmNewReuse64k() { reuseLoop(GNew64k, 65536, [] { return ::operator new(65536); }, [](void* P) { ::operator delete(P); }); }

    // ============================ 单线程 burst ============================

    void bmAllocBurst64() { burstLoop(BurstCount, 64, [] { return AllocatorFacade::allocate(64, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 64, 16); }, [] { AllocatorFacade::flushCurrentThreadCache(); }); }
    void bmMallocBurst64() { burstLoop(BurstCount, 64, [] { return std::malloc(64); }, [](void* P) { std::free(P); }, [] {}); }
    void bmNewBurst64() { burstLoop(BurstCount, 64, [] { return ::operator new(64); }, [](void* P) { ::operator delete(P); }, [] {}); }

    void bmAllocBurst1k() { burstLoop(Burst1k, 1024, [] { return AllocatorFacade::allocate(1024, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 1024, 16); }, [] { AllocatorFacade::flushCurrentThreadCache(); }); }
    void bmMallocBurst1k() { burstLoop(Burst1k, 1024, [] { return std::malloc(1024); }, [](void* P) { std::free(P); }, [] {}); }
    void bmNewBurst1k() { burstLoop(Burst1k, 1024, [] { return ::operator new(1024); }, [](void* P) { ::operator delete(P); }, [] {}); }

    void bmAllocBurst4k() { burstLoop(Burst4k, 4096, [] { return AllocatorFacade::allocate(4096, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 4096, 16); }, [] { AllocatorFacade::flushCurrentThreadCache(); }); }
    void bmMallocBurst4k() { burstLoop(Burst4k, 4096, [] { return std::malloc(4096); }, [](void* P) { std::free(P); }, [] {}); }
    void bmNewBurst4k() { burstLoop(Burst4k, 4096, [] { return ::operator new(4096); }, [](void* P) { ::operator delete(P); }, [] {}); }

    void bmAllocBurst64k() { burstLoop(Burst64k, 65536, [] { return AllocatorFacade::allocate(65536, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 65536, 16); }, [] { AllocatorFacade::flushCurrentThreadCache(); }); }
    void bmMallocBurst64k() { burstLoop(Burst64k, 65536, [] { return std::malloc(65536); }, [](void* P) { std::free(P); }, [] {}); }
    void bmNewBurst64k() { burstLoop(Burst64k, 65536, [] { return ::operator new(65536); }, [](void* P) { ::operator delete(P); }, [] {}); }

    // ============================ 1MB dedicated ===========================

    void bmAllocChurn1m() { burstLoop(Batch1m, 1024 * 1024, [] { return AllocatorFacade::allocate(1024 * 1024, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 1024 * 1024, 16); }, [] {}); }
    void bmMallocChurn1m() { burstLoop(Batch1m, 1024 * 1024, [] { return std::malloc(1024 * 1024); }, [](void* P) { std::free(P); }, [] {}); }
    void bmNewChurn1m() { burstLoop(Batch1m, 1024 * 1024, [] { return ::operator new(1024 * 1024); }, [](void* P) { ::operator delete(P); }, [] {}); }

    // ============================ 零填充 ==================================

    void bmAllocZero64() { burstLoop(BurstCount, 64, [] { return AllocatorFacade::allocate(64, 16, 0, true); }, [](void* P) { AllocatorFacade::deallocate(P, 64, 16); }, [] { AllocatorFacade::flushCurrentThreadCache(); }); }
    void bmCallocZero64() { burstLoop(BurstCount, 64, [] { return std::calloc(64, 1); }, [](void* P) { std::free(P); }, [] {}); }

    // ============================ 多线程 reuse ============================

    void bmAllocMtReuse64()
    {
        mtRun([](std::size_t T) {
            const std::size_t Base = T * MtReusePerThread;
            for (std::size_t I = 0; I < MtReusePerThread; ++I)
            {
                const std::size_t Slot = Base + I;
                if (GAllocMt64.Slots[Slot])
                {
                    AllocatorFacade::deallocate(GAllocMt64.Slots[Slot], 64, 16);
                }
                GAllocMt64.Slots[Slot] = AllocatorFacade::allocate(64, 16);
                touch(GAllocMt64.Slots[Slot], 64);
            }
        });
    }
    void bmMallocMtReuse64()
    {
        mtRun([](std::size_t T) {
            const std::size_t Base = T * MtReusePerThread;
            for (std::size_t I = 0; I < MtReusePerThread; ++I)
            {
                const std::size_t Slot = Base + I;
                if (GMallocMt64.Slots[Slot])
                {
                    std::free(GMallocMt64.Slots[Slot]);
                }
                GMallocMt64.Slots[Slot] = std::malloc(64);
                touch(GMallocMt64.Slots[Slot], 64);
            }
        });
    }
    void bmNewMtReuse64()
    {
        mtRun([](std::size_t T) {
            const std::size_t Base = T * MtReusePerThread;
            for (std::size_t I = 0; I < MtReusePerThread; ++I)
            {
                const std::size_t Slot = Base + I;
                if (GNewMt64.Slots[Slot])
                {
                    ::operator delete(GNewMt64.Slots[Slot]);
                }
                GNewMt64.Slots[Slot] = ::operator new(64);
                touch(GNewMt64.Slots[Slot], 64);
            }
        });
    }

    // ---- 多线程中尺寸 reuse: 4KB / 64KB(中央池 + 页表压力) ----

    template<typename PoolT, std::size_t PerThread>
    void mtReuseLoop(PoolT& Pool, std::size_t Bytes, auto Alloc, auto Free)
    {
        mtRun([&](std::size_t T) {
            const std::size_t Base = T * PerThread;
            for (std::size_t I = 0; I < PerThread; ++I)
            {
                const std::size_t Slot = Base + I;
                if (Pool.Slots[Slot])
                {
                    Free(Pool.Slots[Slot]);
                }
                Pool.Slots[Slot] = Alloc();
                touch(Pool.Slots[Slot], Bytes);
            }
        });
    }

    void bmAllocMtReuse4k() { mtReuseLoop<PtrPool<MtThreads * MtReuse4kPerThread>, MtReuse4kPerThread>(GAllocMt4k, 4096, [] { return AllocatorFacade::allocate(4096, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 4096, 16); }); }
    void bmMallocMtReuse4k() { mtReuseLoop<PtrPool<MtThreads * MtReuse4kPerThread>, MtReuse4kPerThread>(GMallocMt4k, 4096, [] { return std::malloc(4096); }, [](void* P) { std::free(P); }); }
    void bmNewMtReuse4k() { mtReuseLoop<PtrPool<MtThreads * MtReuse4kPerThread>, MtReuse4kPerThread>(GNewMt4k, 4096, [] { return ::operator new(4096); }, [](void* P) { ::operator delete(P); }); }

    void bmAllocMtReuse64k() { mtReuseLoop<PtrPool<MtThreads * MtReuse64kPerThread>, MtReuse64kPerThread>(GAllocMt64k, 65536, [] { return AllocatorFacade::allocate(65536, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 65536, 16); }); }
    void bmMallocMtReuse64k() { mtReuseLoop<PtrPool<MtThreads * MtReuse64kPerThread>, MtReuse64kPerThread>(GMallocMt64k, 65536, [] { return std::malloc(65536); }, [](void* P) { std::free(P); }); }
    void bmNewMtReuse64k() { mtReuseLoop<PtrPool<MtThreads * MtReuse64kPerThread>, MtReuse64kPerThread>(GNewMt64k, 65536, [] { return ::operator new(65536); }, [](void* P) { ::operator delete(P); }); }

    // ---- 多线程中尺寸 burst: 4KB / 64KB ----

    template<std::size_t PerThread>
    void mtBurstLoop(std::size_t Bytes, auto Alloc, auto Free, bool FacadeExit)
    {
        mtRun([&](std::size_t) {
            void* Blocks[PerThread];
            for (std::size_t I = 0; I < PerThread; ++I)
            {
                Blocks[I] = Alloc();
                touch(Blocks[I], Bytes);
            }
            for (std::size_t I = 0; I < PerThread; ++I)
            {
                Free(Blocks[I]);
            }
            if (FacadeExit)
            {
                AllocatorFacade::onThreadExit();
            }
        });
    }

    void bmAllocMtBurst4k() { mtBurstLoop<MtBurst4kPerThread>(4096, [] { return AllocatorFacade::allocate(4096, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 4096, 16); }, true); }
    void bmMallocMtBurst4k() { mtBurstLoop<MtBurst4kPerThread>(4096, [] { return std::malloc(4096); }, [](void* P) { std::free(P); }, false); }
    void bmNewMtBurst4k() { mtBurstLoop<MtBurst4kPerThread>(4096, [] { return ::operator new(4096); }, [](void* P) { ::operator delete(P); }, false); }

    void bmAllocMtBurst64k() { mtBurstLoop<MtBurst64kPerThread>(65536, [] { return AllocatorFacade::allocate(65536, 16); }, [](void* P) { AllocatorFacade::deallocate(P, 65536, 16); }, true); }
    void bmMallocMtBurst64k() { mtBurstLoop<MtBurst64kPerThread>(65536, [] { return std::malloc(65536); }, [](void* P) { std::free(P); }, false); }
    void bmNewMtBurst64k() { mtBurstLoop<MtBurst64kPerThread>(65536, [] { return ::operator new(65536); }, [](void* P) { ::operator delete(P); }, false); }

    // ============================ 多线程 burst ============================

    void bmAllocMtBurst64()
    {
        mtRun([](std::size_t) {
            void* Blocks[MtBurstPerThread];
            for (std::size_t I = 0; I < MtBurstPerThread; ++I)
            {
                Blocks[I] = AllocatorFacade::allocate(64, 16);
                touch(Blocks[I], 64);
            }
            for (std::size_t I = 0; I < MtBurstPerThread; ++I)
            {
                AllocatorFacade::deallocate(Blocks[I], 64, 16);
            }
            AllocatorFacade::onThreadExit();
        });
    }
    void bmMallocMtBurst64()
    {
        mtRun([](std::size_t) {
            void* Blocks[MtBurstPerThread];
            for (std::size_t I = 0; I < MtBurstPerThread; ++I)
            {
                Blocks[I] = std::malloc(64);
                touch(Blocks[I], 64);
            }
            for (std::size_t I = 0; I < MtBurstPerThread; ++I)
            {
                std::free(Blocks[I]);
            }
        });
    }
    void bmNewMtBurst64()
    {
        mtRun([](std::size_t) {
            void* Blocks[MtBurstPerThread];
            for (std::size_t I = 0; I < MtBurstPerThread; ++I)
            {
                Blocks[I] = ::operator new(64);
                touch(Blocks[I], 64);
            }
            for (std::size_t I = 0; I < MtBurstPerThread; ++I)
            {
                ::operator delete(Blocks[I]);
            }
        });
    }

    // ============================ 多线程 1MB ==============================

    void bmAllocMt1m()
    {
        mtRun([](std::size_t) {
            void* Blocks[MtBig];
            for (std::size_t I = 0; I < MtBig; ++I)
            {
                Blocks[I] = AllocatorFacade::allocate(1024 * 1024, 16);
                touch(Blocks[I], 1024 * 1024);
            }
            for (std::size_t I = 0; I < MtBig; ++I)
            {
                AllocatorFacade::deallocate(Blocks[I], 1024 * 1024, 16);
            }
            AllocatorFacade::onThreadExit();
        });
    }
    void bmMallocMt1m()
    {
        mtRun([](std::size_t) {
            void* Blocks[MtBig];
            for (std::size_t I = 0; I < MtBig; ++I)
            {
                Blocks[I] = std::malloc(1024 * 1024);
                touch(Blocks[I], 1024 * 1024);
            }
            for (std::size_t I = 0; I < MtBig; ++I)
            {
                std::free(Blocks[I]);
            }
        });
    }
    void bmNewMt1m()
    {
        mtRun([](std::size_t) {
            void* Blocks[MtBig];
            for (std::size_t I = 0; I < MtBig; ++I)
            {
                Blocks[I] = ::operator new(1024 * 1024);
                touch(Blocks[I], 1024 * 1024);
            }
            for (std::size_t I = 0; I < MtBig; ++I)
            {
                ::operator delete(Blocks[I]);
            }
        });
    }
} // namespace

// ------------------------------------------------------------ 注册
// OpsPerCall = 每次计时调用的 alloc/free 对数(多线程为 8 线程之和),
// 报表按"每对"折算 ns/op; impl 以 "std." 开头者为基准(比值 1.00x)。

// ---- 单线程 reuse ----
PICTOR_BENCHMARK("allocator", "allocator", "reuse.64b", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64B 块 1024 对/调用(单线程)", bmAllocReuse64);
PICTOR_BENCHMARK("allocator", "std.malloc", "reuse.64b", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64B malloc/free 1024 对/调用(单线程)", bmMallocReuse64);
PICTOR_BENCHMARK("allocator", "cpp.new", "reuse.64b", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64B new/delete 1024 对/调用(单线程)", bmNewReuse64);

PICTOR_BENCHMARK("allocator", "allocator", "reuse.1k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 1KB 块 1024 对/调用(单线程)", bmAllocReuse1k);
PICTOR_BENCHMARK("allocator", "std.malloc", "reuse.1k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 1KB malloc/free 1024 对/调用(单线程)", bmMallocReuse1k);
PICTOR_BENCHMARK("allocator", "cpp.new", "reuse.1k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 1KB new/delete 1024 对/调用(单线程)", bmNewReuse1k);

PICTOR_BENCHMARK("allocator", "allocator", "reuse.4k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 4KB 块 1024 对/调用(单线程)", bmAllocReuse4k);
PICTOR_BENCHMARK("allocator", "std.malloc", "reuse.4k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 4KB malloc/free 1024 对/调用(单线程)", bmMallocReuse4k);
PICTOR_BENCHMARK("allocator", "cpp.new", "reuse.4k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 4KB new/delete 1024 对/调用(单线程)", bmNewReuse4k);

PICTOR_BENCHMARK("allocator", "allocator", "reuse.64k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64KB 块 1024 对/调用(单线程)", bmAllocReuse64k);
PICTOR_BENCHMARK("allocator", "std.malloc", "reuse.64k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64KB malloc/free 1024 对/调用(单线程)", bmMallocReuse64k);
PICTOR_BENCHMARK("allocator", "cpp.new", "reuse.64k", "1t", ReusePool, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64KB new/delete 1024 对/调用(单线程)", bmNewReuse64k);

// ---- 单线程 burst ----
PICTOR_BENCHMARK("allocator", "allocator", "burst.64b", "1t", BurstCount, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64B 块 4096 对/调用, 帧尾冲刷缓存(单线程)", bmAllocBurst64);
PICTOR_BENCHMARK("allocator", "std.malloc", "burst.64b", "1t", BurstCount, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64B malloc/free 4096 对/调用(单线程)", bmMallocBurst64);
PICTOR_BENCHMARK("allocator", "cpp.new", "burst.64b", "1t", BurstCount, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64B new/delete 4096 对/调用(单线程)", bmNewBurst64);

PICTOR_BENCHMARK("allocator", "allocator", "burst.1k", "1t", Burst1k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 1KB 块 4096 对/调用, 帧尾冲刷缓存(单线程)", bmAllocBurst1k);
PICTOR_BENCHMARK("allocator", "std.malloc", "burst.1k", "1t", Burst1k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 1KB malloc/free 4096 对/调用(单线程)", bmMallocBurst1k);
PICTOR_BENCHMARK("allocator", "cpp.new", "burst.1k", "1t", Burst1k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 1KB new/delete 4096 对/调用(单线程)", bmNewBurst1k);

PICTOR_BENCHMARK("allocator", "allocator", "burst.4k", "1t", Burst4k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 4KB 块 1024 对/调用, 帧尾冲刷缓存(单线程)", bmAllocBurst4k);
PICTOR_BENCHMARK("allocator", "std.malloc", "burst.4k", "1t", Burst4k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 4KB malloc/free 1024 对/调用(单线程)", bmMallocBurst4k);
PICTOR_BENCHMARK("allocator", "cpp.new", "burst.4k", "1t", Burst4k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 4KB new/delete 1024 对/调用(单线程)", bmNewBurst4k);

PICTOR_BENCHMARK("allocator", "allocator", "burst.64k", "1t", Burst64k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64KB 块 256 对/调用, 帧尾冲刷缓存(单线程)", bmAllocBurst64k);
PICTOR_BENCHMARK("allocator", "std.malloc", "burst.64k", "1t", Burst64k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64KB malloc/free 256 对/调用(单线程)", bmMallocBurst64k);
PICTOR_BENCHMARK("allocator", "cpp.new", "burst.64k", "1t", Burst64k, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64KB new/delete 256 对/调用(单线程)", bmNewBurst64k);

// ---- 1MB dedicated ----
PICTOR_BENCHMARK("allocator", "allocator", "churn.1m", "1t", Batch1m, ::PictorBench::EMeasureMode::PerOp, "", "1MB 分配/释放对(单线程, allocator 走 dedicated)", bmAllocChurn1m);
PICTOR_BENCHMARK("allocator", "std.malloc", "churn.1m", "1t", Batch1m, ::PictorBench::EMeasureMode::PerOp, "", "1MB malloc/free 对(单线程)", bmMallocChurn1m);
PICTOR_BENCHMARK("allocator", "cpp.new", "churn.1m", "1t", Batch1m, ::PictorBench::EMeasureMode::PerOp, "", "1MB new/delete 对(单线程)", bmNewChurn1m);

// ---- 零填充 ----
PICTOR_BENCHMARK("allocator", "allocator", "zero.64b", "1t", BurstCount, ::PictorBench::EMeasureMode::PerOp, "", "64B 零填充分配/释放(单线程)", bmAllocZero64);
PICTOR_BENCHMARK("allocator", "std.calloc", "zero.64b", "1t", BurstCount, ::PictorBench::EMeasureMode::PerOp, "", "64B calloc/free 对(单线程)", bmCallocZero64);

// ---- 多线程 reuse ----
PICTOR_BENCHMARK("allocator", "allocator", "reuse.mt.64b", "8t", MtThreads * MtReusePerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64B 块 2048 对/调用(8 线程)", bmAllocMtReuse64);
PICTOR_BENCHMARK("allocator", "std.malloc", "reuse.mt.64b", "8t", MtThreads * MtReusePerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64B malloc/free 2048 对/调用(8 线程)", bmMallocMtReuse64);
PICTOR_BENCHMARK("allocator", "cpp.new", "reuse.mt.64b", "8t", MtThreads * MtReusePerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64B new/delete 2048 对/调用(8 线程)", bmNewMtReuse64);

// ---- 多线程中尺寸(中央池 + 页表压力) ----
PICTOR_BENCHMARK("allocator", "allocator", "reuse.mt.4k", "8t", MtThreads * MtReuse4kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 4KB 块 2048 对/调用(8 线程)", bmAllocMtReuse4k);
PICTOR_BENCHMARK("allocator", "std.malloc", "reuse.mt.4k", "8t", MtThreads * MtReuse4kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 4KB malloc/free 2048 对/调用(8 线程)", bmMallocMtReuse4k);
PICTOR_BENCHMARK("allocator", "cpp.new", "reuse.mt.4k", "8t", MtThreads * MtReuse4kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 4KB new/delete 2048 对/调用(8 线程)", bmNewMtReuse4k);

PICTOR_BENCHMARK("allocator", "allocator", "reuse.mt.64k", "8t", MtThreads * MtReuse64kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64KB 块 512 对/调用(8 线程)", bmAllocMtReuse64k);
PICTOR_BENCHMARK("allocator", "std.malloc", "reuse.mt.64k", "8t", MtThreads * MtReuse64kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64KB malloc/free 512 对/调用(8 线程)", bmMallocMtReuse64k);
PICTOR_BENCHMARK("allocator", "cpp.new", "reuse.mt.64k", "8t", MtThreads * MtReuse64kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "缓存复用循环: 64KB new/delete 512 对/调用(8 线程)", bmNewMtReuse64k);

// ---- 多线程 burst ----
PICTOR_BENCHMARK("allocator", "allocator", "burst.mt.64b", "8t", MtThreads * MtBurstPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64B 块 8192 对/调用, 线程退出回收缓存(8 线程)", bmAllocMtBurst64);
PICTOR_BENCHMARK("allocator", "std.malloc", "burst.mt.64b", "8t", MtThreads * MtBurstPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64B malloc/free 8192 对/调用(8 线程)", bmMallocMtBurst64);
PICTOR_BENCHMARK("allocator", "cpp.new", "burst.mt.64b", "8t", MtThreads * MtBurstPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64B new/delete 8192 对/调用(8 线程)", bmNewMtBurst64);

PICTOR_BENCHMARK("allocator", "allocator", "burst.mt.4k", "8t", MtThreads * MtBurst4kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 4KB 块 4096 对/调用, 线程退出回收缓存(8 线程)", bmAllocMtBurst4k);
PICTOR_BENCHMARK("allocator", "std.malloc", "burst.mt.4k", "8t", MtThreads * MtBurst4kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 4KB malloc/free 4096 对/调用(8 线程)", bmMallocMtBurst4k);
PICTOR_BENCHMARK("allocator", "cpp.new", "burst.mt.4k", "8t", MtThreads * MtBurst4kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 4KB new/delete 4096 对/调用(8 线程)", bmNewMtBurst4k);

PICTOR_BENCHMARK("allocator", "allocator", "burst.mt.64k", "8t", MtThreads * MtBurst64kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64KB 块 512 对/调用, 线程退出回收缓存(8 线程)", bmAllocMtBurst64k);
PICTOR_BENCHMARK("allocator", "std.malloc", "burst.mt.64k", "8t", MtThreads * MtBurst64kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64KB malloc/free 512 对/调用(8 线程)", bmMallocMtBurst64k);
PICTOR_BENCHMARK("allocator", "cpp.new", "burst.mt.64k", "8t", MtThreads * MtBurst64kPerThread, ::PictorBench::EMeasureMode::PerOp, "", "帧式突发: 64KB new/delete 512 对/调用(8 线程)", bmNewMtBurst64k);

// ---- 多线程 1MB ----
PICTOR_BENCHMARK("allocator", "allocator", "churn.mt.1m", "8t", MtThreads * MtBig, ::PictorBench::EMeasureMode::PerOp, "", "1MB 分配/释放对(8 线程, allocator 走 dedicated)", bmAllocMt1m);
PICTOR_BENCHMARK("allocator", "std.malloc", "churn.mt.1m", "8t", MtThreads * MtBig, ::PictorBench::EMeasureMode::PerOp, "", "1MB malloc/free 对(8 线程)", bmMallocMt1m);
PICTOR_BENCHMARK("allocator", "cpp.new", "churn.mt.1m", "8t", MtThreads * MtBig, ::PictorBench::EMeasureMode::PerOp, "", "1MB new/delete 对(8 线程)", bmNewMt1m);
