// AllocatorSweep.cpp — 独立 sweep 基准工具: AllocatorFacade vs malloc.
//
// 三维全面比较:
//   1) 分配频率/吞吐   —— 每个测量点输出 ops/sec(每秒分配/释放对数), 即分配频率;
//   2) 分配尺寸        —— 覆盖全部 size-class 边界(16B..256KB)与 dedicated(512KB..4MB);
//   3) 执行分配的线程数 —— 1 / 2 / 4 / 8 / 16 线程(聚合吞吐, 公平比较扩展性).
//
// 两种工作负载:
//   reuse  —— 热循环 alloc+free, 测量稳态峰值分配频率(最高吞吐);
//   burst  —— 帧式突发: 一次分配 K 块、触页、释放、冲刷缓存, 测量帧边界吞吐.
//
// 输出:
//   allocator_sweep.csv —— 机器可读(列: size,threads,scenario,impl,ns_per_op,ops_per_sec,ratio)
//   控制台表格          —— 人类可读.
//
// 公平性: 两种实现执行完全相同的语义负载(同一尺寸/触页/线程数), 每块写首末字节
// 保证页被真实提交; allocator 侧在每线程结束后调用 onThreadExit() 归还 TLS 缓存,
// 与 malloc 的 per-thread 堆在 thread exit 回收对齐.

#include <infra/memory/MemoryAllocator.hpp>

// 兼容别名: 既有基准仍使用 2026-12-12 infra 重构前的嵌套布局 pictor::infra::
// (infra 已平级提升为顶层命名空间 infra), 迁移后删除. 别名要求 infra 已声明,
// 故位于 infra 头之后.
namespace pictor {
namespace infra = ::infra;
}

#include <atomic>
#include <barrier>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace pictor::infra;

namespace
{
    using Clock     = std::chrono::steady_clock;
    using Ms        = std::chrono::milliseconds;

    // 防止编译器把分配结果/循环优化掉.
    volatile std::uintptr_t gSink = 0;

    constexpr std::size_t Sizes[] = {
        16, 24, 32, 48, 64, 80, 96, 128, 256, 512, 1024, 2048, 4096, 8192,
        16384, 32768, 65536, 131072, 262144, 524288, 1048576, 2097152, 4194304
    };
    constexpr int ThreadCounts[] = {1, 2, 4, 8, 16};

    // 触页: 写首字节与末 8 字节, 保证分配确实被提交且两种实现成本一致.
    inline void touch(void* Ptr, std::size_t Bytes)
    {
        if (!Ptr || Bytes == 0) return;
        *static_cast<volatile unsigned char*>(Ptr) = 0x5A;
        if (Bytes >= 8)
        {
            *reinterpret_cast<volatile std::uint64_t*>(
                static_cast<char*>(Ptr) + Bytes - 8) = 0x5A;
        }
        gSink ^= reinterpret_cast<std::uintptr_t>(Ptr);
    }

    struct Row
    {
        std::size_t size       = 0;
        int         threads    = 0;
        const char* scenario   = "";
        const char* impl       = "";
        double      nsPerOp    = 0.0; // 每对 alloc/free 的纳秒
        double      opsPerSec  = 0.0; // 每秒 alloc/free 对数(分配频率)
        double      ratio      = 0.0; // vs malloc
    };

    // ------------------------------------------------------------ 单线程 reuse
    // op() 完成【一对】alloc+free. 先预热, 再计时到目标时长, 返回每对纳秒.
    template<typename OpFn>
    double measureReuseST(OpFn op, Ms WarmMs, Ms MeasMs)
    {
        auto warmUntil = Clock::now() + WarmMs;
        while (Clock::now() < warmUntil) { op(); }

        std::uint64_t count = 0;
        const auto    t0    = Clock::now();
        const auto    deadline = t0 + MeasMs;
        while (Clock::now() < deadline) { op(); ++count; }
        const auto t1 = Clock::now();
        const double ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        return ns / static_cast<double>(count > 0 ? count : 1);
    }

    // ------------------------------------------------------------ 多线程 reuse
    // 每个线程做同一 op(), 用 barrier 对齐后计时 MeasMs; 返回【聚合】每对纳秒
    // (总耗时 / 总对数), 因此 ops/sec 直接反映多线程扩展后的总分配频率.
    template<typename OpFn>
    double measureReuseMT(OpFn op, int Threads, Ms WarmMs, Ms MeasMs)
    {
        std::atomic<std::uint64_t> total{0};
        std::barrier               gate(Threads + 1);
        std::vector<std::thread>   workers;
        workers.reserve(Threads);
        for (int t = 0; t < Threads; ++t)
        {
            workers.emplace_back([&]() {
                auto warmUntil = Clock::now() + WarmMs;
                while (Clock::now() < warmUntil) { op(); }
                gate.arrive_and_wait();

                std::uint64_t c = 0;
                const auto    deadline = Clock::now() + MeasMs;
                while (Clock::now() < deadline) { op(); ++c; }
                total.fetch_add(c, std::memory_order_relaxed);
                // 归还本线程 TLS 缓存, 与 malloc 线程退出回收对齐.
                AllocatorFacade::onThreadExit();
            });
        }
        gate.arrive_and_wait();
        const auto t0 = Clock::now();
        for (auto& th : workers) th.join();
        const auto t1 = Clock::now();
        const double ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        const std::uint64_t count = total.load(std::memory_order_relaxed);
        return ns / static_cast<double>(count > 0 ? count : 1);
    }

    // ------------------------------------------------------------ 单线程 burst
    // 一帧 = 分配 FrameCount 块 + 触页 + 释放 + 冲刷缓存(仅 allocator).
    // 返回每对 alloc/free 的纳秒(帧耗时 / FrameCount).
    template<typename AllocFn, typename FreeFn, typename FlushFn>
    double measureBurstST(std::size_t Bytes, std::size_t FrameCount,
                          AllocFn alloc, FreeFn free, FlushFn flush,
                          Ms WarmMs, Ms MeasMs)
    {
        std::vector<void*> blocks(FrameCount);
        auto runFrame = [&]() {
            for (std::size_t i = 0; i < FrameCount; ++i)
            {
                blocks[i] = alloc();
                touch(blocks[i], Bytes);
            }
            for (std::size_t i = 0; i < FrameCount; ++i) free(blocks[i]);
            flush();
        };

        auto warmUntil = Clock::now() + WarmMs;
        while (Clock::now() < warmUntil) { runFrame(); }

        std::uint64_t frames = 0;
        const auto    t0     = Clock::now();
        const auto    deadline = t0 + MeasMs;
        while (Clock::now() < deadline) { runFrame(); ++frames; }
        const auto t1 = Clock::now();
        const double ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        const double perFrame = ns / static_cast<double>(frames > 0 ? frames : 1);
        return perFrame / static_cast<double>(FrameCount);
    }

    // ------------------------------------------------------------ 多线程 burst
    template<typename AllocFn, typename FreeFn, typename FlushFn>
    double measureBurstMT(std::size_t Bytes, std::size_t FrameCount, int Threads,
                          AllocFn alloc, FreeFn free, FlushFn flush,
                          Ms WarmMs, Ms MeasMs)
    {
        std::atomic<std::uint64_t> total{0};
        std::barrier               gate(Threads + 1);
        std::vector<std::thread>   workers;
        workers.reserve(Threads);
        for (int t = 0; t < Threads; ++t)
        {
            workers.emplace_back([&]() {
                std::vector<void*> blocks(FrameCount);
                auto runFrame = [&]() {
                    for (std::size_t i = 0; i < FrameCount; ++i)
                    {
                        blocks[i] = alloc();
                        touch(blocks[i], Bytes);
                    }
                    for (std::size_t i = 0; i < FrameCount; ++i) free(blocks[i]);
                    flush();
                };
                auto warmUntil = Clock::now() + WarmMs;
                while (Clock::now() < warmUntil) { runFrame(); }
                gate.arrive_and_wait();

                std::uint64_t c = 0;
                const auto    deadline = Clock::now() + MeasMs;
                while (Clock::now() < deadline) { runFrame(); ++c; }
                total.fetch_add(c * FrameCount, std::memory_order_relaxed);
                AllocatorFacade::onThreadExit();
            });
        }
        gate.arrive_and_wait();
        const auto t0 = Clock::now();
        for (auto& th : workers) th.join();
        const auto t1 = Clock::now();
        const double ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        const std::uint64_t count = total.load(std::memory_order_relaxed);
        return ns / static_cast<double>(count > 0 ? count : 1);
    }

    // 帧突发块数: 小尺寸多块、大尺寸少块, 控制每帧内存规模.
    std::size_t frameCountFor(std::size_t size)
    {
        if (size <= 1024) return 4096;
        if (size <= 16384) return 1024;
        if (size <= 262144) return 256;
        return 32;
    }

    std::string formatOps(double ops)
    {
        char buf[64];
        if (ops >= 1e9) std::snprintf(buf, sizeof(buf), "%.2f G/s", ops / 1e9);
        else if (ops >= 1e6) std::snprintf(buf, sizeof(buf), "%.2f M/s", ops / 1e6);
        else if (ops >= 1e3) std::snprintf(buf, sizeof(buf), "%.2f K/s", ops / 1e3);
        else std::snprintf(buf, sizeof(buf), "%.0f/s", ops);
        return buf;
    }

    bool writeCsv(const std::string& path, const std::vector<Row>& rows)
    {
        std::FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
        std::fprintf(f, "size_bytes,threads,scenario,impl,ns_per_op,ops_per_sec,ratio_vs_malloc\n");
        for (const Row& r : rows)
        {
            std::fprintf(f, "%zu,%d,%s,%s,%.3f,%.3f,%.3f\n",
                         r.size, r.threads, r.scenario, r.impl,
                         r.nsPerOp, r.opsPerSec, r.ratio);
        }
        std::fclose(f);
        return true;
    }
} // namespace

int main(int Argc, char** Argv)
{
    AllocatorFacade::configure(AllocatorConfig{});

    std::string outDir = ".";
    if (Argc > 1) outDir = Argv[1];

    const Ms WarmMs{30};
    const Ms MeasMsST{100};
    const Ms MeasMsMT{140};

    std::vector<Row> rows;
    rows.reserve(2 * 2 * (sizeof(Sizes) / sizeof(Sizes[0])) * (sizeof(ThreadCounts) / sizeof(ThreadCounts[0])));

    const auto facadeAlloc = [](std::size_t s) { return AllocatorFacade::allocate(s, 16); };
    const auto facadeFree  = [](void* p, std::size_t s) { AllocatorFacade::deallocate(p, s, 16); };

    std::printf("[sweep] environment: %s, %d logical CPU(s)\n",
#if defined(_WIN32)
                "Windows",
#else
                "generic",
#endif
                static_cast<int>(std::thread::hardware_concurrency()));
    std::printf("[sweep] unit: ns per alloc/free pair (lower is better); ratio vs malloc (<1.00x = faster)\n\n");

    for (std::size_t size : Sizes)
    {
        for (int threads : ThreadCounts)
        {
            // ---- reuse (分配频率/吞吐) ----
            for (int pass = 0; pass < 2; ++pass)
            {
                const bool facade = (pass == 0);
                const char* impl = facade ? "allocator" : "malloc";
                const double ns = facade
                    ? (threads == 1
                           ? measureReuseST([&]() { void* p = facadeAlloc(size); touch(p, size); facadeFree(p, size); }, WarmMs, MeasMsST)
                           : measureReuseMT([&]() { void* p = facadeAlloc(size); touch(p, size); facadeFree(p, size); }, threads, WarmMs, MeasMsMT))
                    : (threads == 1
                           ? measureReuseST([&]() { void* p = std::malloc(size); touch(p, size); std::free(p); }, WarmMs, MeasMsST)
                           : measureReuseMT([&]() { void* p = std::malloc(size); touch(p, size); std::free(p); }, threads, WarmMs, MeasMsMT));
                Row r{size, threads, "reuse", impl, ns, ns > 0 ? 1e9 / ns : 0.0, 0.0};
                rows.push_back(r);
            }

            // ---- burst (帧式突发) ----
            const std::size_t frame = frameCountFor(size);
            for (int pass = 0; pass < 2; ++pass)
            {
                const bool facade = (pass == 0);
                const char* impl = facade ? "allocator" : "malloc";
                const double ns = facade
                    ? (threads == 1
                           ? measureBurstST(size, frame,
                                            [&]() { return facadeAlloc(size); },
                                            [&](void* p) { facadeFree(p, size); },
                                            []() { AllocatorFacade::setCurrentFrame(1); },
                                            WarmMs, MeasMsST)
                           : measureBurstMT(size, frame, threads,
                                            [&]() { return facadeAlloc(size); },
                                            [&](void* p) { facadeFree(p, size); },
                                            []() { AllocatorFacade::setCurrentFrame(1); },
                                            WarmMs, MeasMsMT))
                    : (threads == 1
                           ? measureBurstST(size, frame,
                                            [&]() { return std::malloc(size); },
                                            [&](void* p) { std::free(p); },
                                            []() {}, WarmMs, MeasMsST)
                           : measureBurstMT(size, frame, threads,
                                            [&]() { return std::malloc(size); },
                                            [&](void* p) { std::free(p); },
                                            []() {}, WarmMs, MeasMsMT));
                Row r{size, threads, "burst", impl, ns, ns > 0 ? 1e9 / ns : 0.0, 0.0};
                rows.push_back(r);
            }
        }
    }

    // 后处理: 计算 ratio = allocator.nsPerOp / malloc.nsPerOp(同 size/threads/scenario).
    for (Row& a : rows)
    {
        if (std::strcmp(a.impl, "allocator") != 0) continue;
        for (const Row& m : rows)
        {
            if (std::strcmp(m.impl, "malloc") != 0) continue;
            if (a.size == m.size && a.threads == m.threads &&
                std::strcmp(a.scenario, m.scenario) == 0)
            {
                a.ratio = m.nsPerOp > 0 ? a.nsPerOp / m.nsPerOp : 0.0;
                break;
            }
        }
    }

    // 打印分组表格(每 (size) 一行, 按线程与场景分列).
    std::printf("%-10s %-5s %-10s %-16s %-16s %-16s %-16s\n",
                "size", "thr", "scenario", "alloc ns/op", "malloc ns/op", "ratio", "alloc ops/s");
    std::printf("--------------------------------------------------------------------------\n");
    for (std::size_t size : Sizes)
    {
        for (int threads : ThreadCounts)
        {
            for (const char* scenario : {"reuse", "burst"})
            {
                const Row* a = nullptr;
                const Row* m = nullptr;
                for (const Row& r : rows)
                {
                    if (r.size == size && r.threads == threads && r.scenario == scenario)
                    {
                        if (std::strcmp(r.impl, "allocator") == 0) a = &r;
                        else m = &r;
                    }
                }
                if (!a || !m) continue;
                std::printf("%-10zu %-5d %-10s %-16.2f %-16.2f %-15.2fx %s\n",
                            size, threads, scenario, a->nsPerOp, m->nsPerOp, a->ratio,
                            formatOps(a->opsPerSec).c_str());
            }
        }
    }

    const std::string csvPath = outDir + "/allocator_sweep.csv";
    if (writeCsv(csvPath, rows))
    {
        std::printf("\n[sweep] CSV written to: %s\n", csvPath.c_str());
    }
    else
    {
        std::printf("\n[sweep] failed to write CSV to: %s\n", csvPath.c_str());
    }
    return 0;
}
