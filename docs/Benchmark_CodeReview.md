# Benchmark.hpp 代码评审与 C++23 重构说明

> 评审对象：`src/infra/tracer/Benchmark.hpp`（评审前版本，1652 行）
> 评审基准：现代性能测试工具的通用要求（Google Benchmark / Catch2 Benchmark / nonius 等）
> 行号均指向评审前的旧文件。

---

## 0. 总体结论

旧实现是一个设计方向正确、结构清晰的轻量级 benchmark 框架（迭代基准 + 按帧分析 + Chrome Trace，
统一 JsonWriter），但存在 **3 个会直接破坏测量正确性的严重问题**、**若干数值与热路径开销问题**，
并且相对现代 benchmark 工具缺少 **8 项关键能力**（最重要的是死代码消除防护、重复轮统计、百分位数）。
本次已基于 C++23 完成重构，**全部修复 + 补齐核心能力，同时保持对现有调用方（tests/benchmark）的
源码级兼容**。

---

## 1. Bug 清单

### A 级 —— 破坏测量正确性

| # | 位置 | 问题 | 影响 | 修复 |
|---|------|------|------|------|
| A1 | L55 | `using Clock = std::chrono::high_resolution_clock;`。`high_resolution_clock` 是否单调**由实现决定**：libstdc++（GCC/Clang Linux）上它是 `system_clock` 的别名，NTP 校时会导致时间回跳。 | 测得**负耗时**（L912 的 `< 0` 钳制只是掩盖症状）、跨校时测量完全失真。 | 测量统一改用 `std::chrono::steady_clock`；trace 时间戳单独用 `system_clock`（墙上时钟，用于与系统日志对齐）。 |
| A2 | L1417–1420 | 方差用 `E[x²] − (E[x])²` 计算。以纳秒计的值（~1e6–1e9）平方后相减，当离散相对均值很小（benchmark 的常态）时发生**灾难性抵消**，结果可为负。 | 负方差被钳成 0 → 稳定的 benchmark 报告 stddev = 0，掩盖真实抖动。 | 改用 Welford 在线算法累计均值与 M2，输出**样本**标准差（n−1，与 Google Benchmark 一致）。 |
| A3 | L936–951 + L1498 | 帧模式下 `ShouldStoreMeasurements` **默认 true**，因此**每次计时都在持锁状态下完整序列化一条 JSON**——即使用户只调用 `getStats()`。 | 测量工具自身的开销（string 分配、JSON 转义）被计入每个被测区段，热路径开销可达微秒级，破坏测量本身。 | 改为**惰性序列化**：热路径只累计 Welford 统计 + 轻量 record 构建；JSON 仅在 sink 使能或显式导出时序列化，且在锁外执行。 |

### B 级 —— 影响健壮性 / 极端场景

| # | 位置 | 问题 | 影响 | 修复 |
|---|------|------|------|------|
| B1 | L165–184 | `formatDouble` 对 NaN/Inf 输出 `"nan"` / `"inf"`。 | JSON 标准不允许这三个字面量 → 输出的 JSON 非法（下游解析器直接失败）。 | 非有限值统一输出 `null`。 |
| B2 | L510–522 | 自动校准只用**单次调用**估计单次耗时。 | 冷分支 / 调度毛刺 / 首次缺页都会让迭代数偏差数量级，`TargetTotalNanoseconds` 无法兑现（可能差 100 倍）。 | 多轮增长校准（每轮迭代数 ×10，直到累计 ≥ 目标的 1/4 或触顶），与 Google Benchmark 思路一致。 |
| B3 | L531–533 | `reserve(1<<20)` 只是预留，`push_back` 无任何上限。 | `ShouldMeasureIndividualTimes` + 自动校准出 ~1e9 迭代 → 8 GB 内存，直接 OOM。 | 全轮次样本总量上限 4M（约 32 MB），超出自动**等距抽样**，文档注明。 |
| B4 | L480–490 | 同名注册**静默丢弃**，无任何诊断。 | 两个不同 benchmark 撞名时其中一个无声消失，且用户无法察觉。 | 保留跨 TU 去重语义（多 TU 包含同一头文件的场景依赖它），新增 `containsBenchmark / registeredBenchmarkCount / registeredBenchmarkNames` 供自查，文档明确该语义。 |
| B5 | L1289–1292 | Trace 输出 `pid/tid` 恒为 0，事件按记录顺序输出。 | 多线程场景下所有线程的区间无法区分；Perfetto 对乱序 ts 的处理不佳。 | 记录真实线程 id（`std::hash<std::thread::id>`），事件按 `ts` 排序后输出。 |
| B6 | L1472 | File sink 每条测量**重新 open/append/close** 文件。 | 每帧多段时 syscall 开销巨大；写失败被静默吞掉。 | 管理器持有常开文件句柄（sink 锁保护），写失败输出告警。 |
| B7 | L1362–1372 | 段查找是 `std::vector` 线性扫描。 | N 个命名段 → O(n²) 累计开销。 | `unordered_map<string, size_t>` 索引 + 保持插入顺序的 vector。 |
| B8 | L386–421 | `ETimeUnit` 没有微秒档；`Minute` 的名字是 `"min"` 与 `"hour"/"second"` 风格不一致。 | 微秒是嵌入式/单次调用级基准最常用的单位档位。 | 新增 `Microsecond`（`"us"`）；`"min"` 保留（ISO 风格，避免破坏已有输出）。 |
| B9 | L690–720 vs L1131–1157 | 错误处理风格分裂：自由函数 `writeJson` 抛异常，manager 的 `write*` 吞异常返回 int。 | 调用方无法拿到错误上下文，同一头文件两套约定。 | 保留既有签名（兼容），文档标注；新增 `runMain` 统一走抛异常 + 显式捕获。 |
| B10 | L1572–1586 | `mark()` 用 `Clock::now()` 直取（与 `Detail::getTimePoint` 不一致），且 `Checkpoints` 无预留。 | 热路径 vector 重分配。 | 统一时间获取入口，`reserve(8)`。 |
| B11 | L468/119/1638 | `std::function<void()>` 要求可拷贝；`BENCHMARK` 宏 `&Function` 只接受函数指针。 | 捕获 move-only 资源（`unique_ptr` 等）的 lambda 无法注册。 | 注册表改用 C++23 `std::move_only_function<void()>`；新增 `BENCHMARK_CAPTURE`。 |
| B12 | L74–94 | Options 无校验：负 `TargetTotalNanoseconds`、`MinIterations > MaxIterations` 静默产出 1 次迭代。 | 配置错误无法定位。 | 统一 `sanitizeOptions()` 钳制并文档化。 |
| B13 | L1613–1617 | `measure()` 无 `[[nodiscard]]`。 | 丢弃返回的计时器（立刻析构、记为 0）是常见误用，无编译期提示。 | 加 `[[nodiscard]]`。 |

### C 级 —— 工程 / 风格

| # | 问题 | 说明 |
|---|------|------|
| C1 | `formatDouble` 依赖 iostream + locale（每次 `imbue`），慢且与 locale 耦合。 | 改用 `std::to_chars`（chars_format::fixed），无 locale、快一个数量级。 |
| C2 | 宏卫生：`BM_CONCAT` 污染全局命名空间；`__LINE__` 拼接导致同一行无法放两个计时器。 | 保留 `__LINE__` 策略（兼容现有宏），文档注明限制。 |
| C3 | 头文件注释自述 "C++11"，实际项目已 C++23。 | 文档已更新。 |
| C4 | `JsonWriter` 无 move/预留；大量 `Out += expr` 产生临时串。 | 加 `reserve`，方法参数改 `std::string_view`。 |
| C5 | `WarmupIterations` 默认 1，偏少；无最小预热时长概念。 | 保留字段语义（调用方已自行设 2），文档建议。 |

---

## 2. 功能欠缺清单（对照现代 benchmark 工具）

| # | 能力 | 旧实现 | 本次重构 |
|---|------|--------|----------|
| 1 | **死代码消除防护**（DoNotOptimize / ClobberMemory） | ❌ 无。编译器可把被测代码整体优化掉，用户只能手写 `volatile`（见 HashTableBenchmark.cpp L60 的 `GSink`） | ✅ `Bm::doNotOptimize` / `Bm::clobberMemory`，测量循环内置屏障 |
| 2 | **重复轮（repetitions）聚合统计** | ❌ 单次运行，噪声无法量化 | ✅ `Options.Repetitions`，输出轮间 stddev |
| 3 | **百分位数** p90/p95/p99 | ❌ 只有 min/max/median | ✅ 个体计时开启时输出 |
| 4 | **自动校准健壮性** | 单样本估计（见 B2） | ✅ 多轮增长校准 |
| 5 | **循环开销扣除** | ❌ 计时含循环与屏障开销 | ✅ `Options.ShouldSubtractLoopOverhead`（默认 false，保持既有数字可比） |
| 6 | **微秒单位** | ❌ | ✅ `ETimeUnit::Microsecond` |
| 7 | **lambda / 带参基准** | ❌ 只接受函数指针 | ✅ `BENCHMARK_CAPTURE(fn, name, args...)` |
| 8 | **Fixture（SetUp/TearDown）** | ❌ | ✅ `BENCHMARK_F(Fixture, Method)`（按调用级；说明见 §4） |
| 9 | **move-only 可调用对象** | ❌ `std::function` 要求可拷贝 | ✅ `std::move_only_function` |
| 10 | **内置 CLI / 入口** | ❌ 测试层手写参数解析 | ✅ `BENCHMARK_MAIN()`：`--filter/--list/--out/--time-unit/--min-time-ms/--iterations/--repetitions/--help`，通配符 `*`/`?` |
| 11 | **计时器暂停 / 恢复 / 查询** | ❌ | ✅ `pause()/resume()/elapsedNanoseconds()/isActive()/isPaused()` |
| 12 | **帧模式低开销**（惰性 JSON、O(1) 段查找、常开文件 sink、Welford） | ❌ 见 A3/B6/B7 | ✅ |
| 13 | **Trace 线程区分 + 事件排序** | ❌ 见 B5 | ✅ |
| 14 | **注册表自查**（同名冲突诊断） | ❌ 见 B4 | ✅ 查询接口 |

### 未纳入本次重构（列为后续工作）

- **Google-Benchmark 风格 `State&` 接口**（`state.PauseTiming/ResumeTiming/SetBytesProcessed/SetLabel/counters`）：需要把被测函数签名从 `void()` 改为 `void(State&)`，与现有 40+ 个 `void()` 基准不兼容；代价收益比低，列为后续。
- **多线程并行基准**（`ThreadRange` / 线程池）：需要引入线程池与 barrier，超出现有工程需求。
- **BigO 复杂度拟合、内存/分配统计、用户自定义计数器、JSONL 流式 trace**：后续按需添加。

---

## 3. 重构变更摘要

### 3.1 完全兼容（源码级）

以下 API 原样保留，`tests/benchmark` 三个文件 + `BenchmarkCommon.hpp` 无需任何改动：

- `Bm::BenchmarkOptions`（原 6 个字段全部保留，新增 2 个带默认值字段）
- `Bm::BenchmarkResult`（原字段保留，新增聚合/百分位字段）
- `Bm::ETimeUnit`（原 5 个枚举值保留，新增 `Microsecond`）
- `Bm::runOne(name|entry, options)`、`Bm::runAll(options)`、`Bm::runAll(path, options)`
- `Bm::serializeJson / writeJson`（JSON 只增键，不减键）
- `Bm::registerBenchmark(name, fn)`（改为模板，函数指针 / std::function / lambda 均可用）
- `Bm::Detail::JsonWriter`（`BenchmarkCommon.hpp` 直接依赖它）
- `Bm::BenchmarkManager / ThreadSafeBenchmarkManager / BenchmarkTimer / ThreadSafeBenchmarkTimer`
- `BENCHMARK / BENCHMARK_NAME / BM_SCOPED_TIMER / BM_SCOPED_TIMER_THREAD_SAFE`

### 3.2 行为变化（有意为之）

| 变化 | 说明 |
|------|------|
| 时钟 | `Clock` 从 `high_resolution_clock` 改为 `steady_clock`（修复 A1） |
| stddev 语义 | 由总体标准差（÷n）改为**样本**标准差（÷(n−1)），与 Google Benchmark 一致 |
| 帧模式默认热路径 | 不再每次计时序列化 JSON（修复 A3）；`getMeasurementLog/writeMeasurementLog/serializeTrace` 等导出时机不变 |
| 非有限浮点 | JSON 中输出 `null` 而非非法的 `nan/inf`（修复 B1） |
| `ETimeUnit::Minute` | 名称保持 `"min"` 不变 |
| 校准算法 | 多轮增长（修复 B2），`TargetTotalNanoseconds` 兑现更准 |

---

## 4. 新用法速览

```cpp
#include <infra/tracer/Benchmark.hpp>
#include <cmath>

static void benchSqrt()
{
    double Sum = 0.0;
    for (int I = 0; I < 1000; ++I) {
        Sum += std::sqrt(static_cast<double>(I));
    }
    Bm::doNotOptimize(Sum); // 防止整段被优化掉
}
BENCHMARK(benchSqrt);
BENCHMARK_MAIN(); // 自动 main：--filter=*sqrt* --list --out=r.json --repetitions=3

// lambda 带参基准
static void benchScale(int K) { /* ... */ }
BENCHMARK_CAPTURE(benchScale, x10, 10);

// fixture（SetUp/TearDown 按调用级执行，适配 void() 模型）
struct MyFixture {
    void SetUp() {}
    void TearDown() {}
    void Run() { benchSqrt(); }
};
BENCHMARK_F(MyFixture, Run);

// 帧计时：暂停 / 恢复 / 打桩
void frame() {
    Bm::BenchmarkTimer Timer("render");
    Timer.mark("cull");
    Timer.pause();          // 不计入耗时
    Timer.resume();
    Timer.mark("draw");
    // Timer.elapsedNanoseconds() / isActive()
}
```

---

## 5. 验证记录

- 独立冒烟 TU ×2（全 API + `BENCHMARK_MAIN` 命令行）在 MSVC 19.51（`/std:c++latest`，即 CMake
  `cxx_std_23` 在 MSVC 下的映射，`/W4 /utf-8`）下零警告编译；迭代基准（含 repetitions、
  百分位、BENCHMARK_CAPTURE、BENCHMARK_F）、帧计时（mark/pause/resume/移动语义）、
  File sink、JSONL 日志、stats JSON 与 Chrome Trace 全部经 `ConvertFrom-Json` 校验合法；
- `InfraTests`（含 BenchmarkMain / HashTableBenchmark / RBTreeBenchmark 三个 TU）重编通过，
  `bench --list`（54 个基准）与 `bench --filter=findHit` 实跑正常，`bench_raw.json /
  bench_report.json / bench_report.md` 输出合法。
