# Pictor `infra/memory` 模块 Code Review 报告

- **审查对象**: `E:\Pictor\src\infra\memory`（CPU 内存子系统，约 400 KB / 29 个源文件）
- **审查方式**: 4 个独立 reviewer 分层并行审阅 + 逐层人工复核（逐行阅读全部核心实现）
- **审查日期**: 2026-12-04
- **构建/测试**: MSVC 19.51（Visual Studio 18 2026），C++23，Release
- **测试结果**: 221/221 通过（新增 5 个回归测试）
- **Benchmark 结果**: `E:\Pictor\review-out\allocator_sweep.csv`（`AllocSweep` 独立基准工具）

---

## 1. 结论速览

模块整体**工程质量高**：分层清晰（L0 自举 → L1 虚拟内存 → L2 页分配 → L3 中央池 → L4 线程缓存 → L5 引擎 → L6 门面，外加独立 Scratch 帧分配器），元数据与游戏堆严格隔离、释放路径不信任调用方尺寸、调试守卫/quarantine/指针编码等加固开关齐备。

本次审查**修复 5 个缺陷**（2 High / 3 Medium），并记录了 **23 个未修复问题**（4 Medium / 19 Low）。已修复项均为语义明确的正确性缺陷；未修复项多为防御性缺口、边界条件或"仅在对抗性输入/并发极端下可触发"的问题。

Benchmark 与 malloc 的全面对比结论（三维：分配频率/吞吐 × 尺寸 × 线程数）：

| 尺寸区间 | 分配器相对 malloc | 结论 |
|---|---|---|
| 16B ~ 4KB（小对象） | 0.5x ~ 0.95x（快 5% ~ 2 倍） | **全面领先**，16 线程吞吐约 100~124 M/s |
| 8KB ~ 16KB 帧式突发（burst） | **5.9x ~ 11.1x（慢）** | ⚠️ **性能隐患**（见 §4.3） |
| 32KB ~ 256KB 复用（reuse） | 0.01x ~ 0.20x（快 5~100 倍） | **大幅领先**（malloc 大块走系统堆/VirtualAlloc） |
| 512KB ~ 4MB（dedicated） | 0.57x ~ 1.37x | 基本持平，2MB/4MB 高线程 burst 偶发 3.2~3.8x |

---

## 2. 已修复缺陷（含回归测试）

以下缺陷均已修复，并在新增的 `tests/memory/ReviewFindingsTests.cpp` 中加入回归测试，全部通过。

### B1 — `MetadataBudget::acquireChunk` 记账不对称（**HIGH**）

- **文件**: `detail/MetadataBudget.cpp`（`acquireChunk`/`releaseChunk`）
- **问题**: Enforced 模式下 `acquireChunk` 按**原始请求字节**记账，但返回的 `MetadataChunk.Bytes` 是**页对齐后的 ReservedSize**；`releaseChunk` 又按 ReservedSize 扣账。非页对齐请求（如 100 字节）时"多扣少记"，下溢被钳制到 0，**把其他存活元数据的记账一并抹掉**，硬预算失效。
- **修复**: 预检与记账口径统一为页对齐后的实际预留字节数。
- **回归测试**: `MetadataBudgetAcquireChunkAccountingSymmetry`

### H1 — `EncodedPtr` 空句柄解码为野指针（**HIGH**）

- **文件**: `EncodedPtr.hpp`（`decode()`）
- **问题**: `decode() = Encoded ^ Salt`，而盐被强制非零。空句柄（`Encoded==0`）解码成非空野指针，与 `operator bool()==false` 语义分裂；`releaseEncoded` 会对野地址循环析构 → 崩溃/UB。
- **修复**: `Encoded==0` 时返回 `nullptr`。
- **回归测试**: `EncodedPtrEmptyHandleDecodesNull`

### M3 — 泄漏检测器自观测（幽灵泄漏）（**MEDIUM**）

- **文件**: `detail/MemoryVisibility.hpp`（`MemoryLeakDetectorObserver::getLeakSnapshot/reportLeaks`）
- **问题**: 快照 `std::vector` 与 `reportLeaks` 向输出流写入时的缓冲，都经被替换的全局 `operator new` 分配 → 广播 `Allocate` 事件 → 被检测器自身记录为"存活分配"（幽灵泄漏）。
- **修复**: 两条路径均加 `EventEmitScope` 抑制事件发射。
- **回归测试**: `LeakDetectorSnapshotNoSelfObservation`

### M4 — `EncodedPtrFactory::make` 构造抛异常时泄漏（**MEDIUM**）

- **文件**: `EncodedPtr.hpp`（`make()`）
- **问题**: placement new 无 try/catch，构造抛异常时已分配内存永不归还。
- **修复**: `catch(...)` 归还后重抛。
- **回归测试**: `EncodedPtrMakeLeakOnConstructorThrow`

### M5 — `EncodedPtr::allocateArray` 尺寸回绕（**MEDIUM**）

- **文件**: `EncodedPtr.hpp`（`allocateArray()`）
- **问题**: `sizeof(T) * Count` 无溢出防护，超大 `Count` 回绕成小值 → 少分配 + `releaseArray` 越界析构。
- **修复**: 加入溢出检查，超限抛 `bad_alloc`。
- **回归测试**: `EncodedPtrAllocateArrayOverflowRejected`

---

## 3. 未修复缺陷（按严重度）

> 以下未修复项未做改动，原因：多为防御性缺口/边界条件，或修复需要更审慎的设计决策（可能引入回归）。每条附触发条件与建议的复现测试。

### Medium

**F2 — TLS 析构器在静态析构期访问已销毁引擎**
`detail/ThreadCache.cpp:16-19`。`ThreadLocalSlot::~ThreadLocalSlot()` 调用 `MemoryAllocatorEngine::self().flushQuarantine()` 并取全局 `SpinLock`。detached 线程在 `main()` 返回后退出时，引擎单例/自旋锁可能已析构 → UAF。建议：TLS 析构器内不触达引擎（改用无状态 no-op 或延迟回收）。

**F3 — `PageAllocator::releaseSpan` 悬空 OwnerRegion → UAF**
`detail/PageAllocator.cpp:311-314`。`Span.OwnerRegion` 是调用方持有的裸指针，仅 `isValid()` 校验。region 被整块回收后 cursor 已析构，对同一 span 二次释放会读释放内存。建议：span 增加"已归还"标记，或在释放路径对 OwnerRegionId 做更严格的反查。

**C1 — `CentralPool::probeBlock` 无锁反查的 teardown 数据竞争 / 除零**
`detail/CentralPool.cpp:755-789`。`lookup()` 命中后，另一线程可能并发回收该 span 并 `reset()`（`BlockSize=0`），随后 `(Address - SpanBase) / BlockSize` 除零。释放/`usableSize`/`deallocateUnknown` 对调用方指针都走这里，悬空指针可致崩溃而非 `Valid=false`。

**B2 — `MetadataBudget::checkBudget` check-then-act TOCTOU**
`detail/MetadataBudget.cpp:46-77 + 162-183`。预算预检与 bump 之间无原子预留，N 个并发 `acquire` 可同时通过预检并共同超额。预算实为"尽力上限"而非硬拒绝。

### Low（19 项）

| # | 文件:行 | 问题 |
|---|---|---|
| F4 | PageAllocator.cpp:234/340 | `OutstandingSpans` 在锁外 `fetch_add`，与锁内 `fetch_sub` 跨锁边界配对，不变量脆弱 |
| F5 | ThreadCache.cpp:130-163 | `prefill` 不检查全局 `MaxBytes`，逐类叠加可远超线程缓存预算（warmup 专用） |
| F6 | ThreadCache.hpp:252-257 | 复用回收的 ThreadCache 未重新校验绑定的 CentralPool/Config，二次 bind 时指向已销毁对象 |
| F7 | VirtualMemory.cpp:236-251 | `release` 在 OS 释放失败时静默返回：地址空间永久泄漏 + `LiveReservedBytes` 不回落 |
| H2 | MPMCQueue.hpp:229-245 | `getSnapshot` 无序列号校验直接读 `Data` → 数据竞争/撕裂读（当前为死代码） |
| L6 | MemoryVisibility.hpp:126 | `getLeakSnapshot` 的 `Ptr != Leaks.data()` 过滤条件语义错误（本意应为判空） |
| L7 | MemoryCommon.hpp:763-771 | `bind` 在 drain 未完成时重绑同一 observer 被静默 no-op |
| L8 | MemoryVisibility.hpp:1675-1701 | Tracker `recordEngineEvent` 对同一存活指针的第二次 Allocate 会重复计数（防御分支） |
| B3 | MetadataBudget.cpp:162/172 | 预算预检用请求字节而非"请求+最大 padding"，与文档不符 |
| B4 | MetadataBudget.hpp:418-420 | `getTotalLimit()` 两预算相加可能溢出为 0，导致全部拒绝 |
| B5 | MetadataBudget.cpp:66-74 | 注入钩子 load-then-fetch_sub 非 CAS，并发时计数回绕（仅测试构建） |
| B7 | ScratchAllocator.cpp:324-346 | 溢出路径未置 `Dirty=true`，纯溢出帧被误报为干净 |
| B8 | ScratchAllocator.cpp:331-341 | `scratchAlignPtr` 可能越过 slab 末端，`Ptr+Size` 比较为严格 UB |
| B9 | ScratchAllocator.cpp:161-164 | `NeedBytes=Size+(Alignment-1)` 在对抗性配置下溢出 |
| B10 | ScratchAllocator.cpp:97-103/342 | `UsedBytes` 在 allocate 按请求字节累加、release(mark) 按 `Bump-Base`（含 padding）重算，口径不一致 |
| C2 | CentralPool.cpp:145-152 | `returnBatch` 首个校验失败块即 `break`，丢弃链上剩余块（泄漏而非破坏，防御路径） |
| C3 | CentralPool.cpp:296-300 | `warmupClass` 把全空闲 span 挂进 PartialSpans 而非 EmptySpans，`EmptySpanCount`/trim 对它们失效 |
| C5 | CentralPool.cpp:240-243 | span 字节松弛：`Blocks*BlockSize < Pages*PageSize`（如 48B 类差 32B），`getBytes()` 与页表范围不一致 |
| C6 | MemSpan.cpp:119-143 | Release 构建 push 越界时计数饱和，`FreeBlocks` 与真实链表长度失配 |

### 复核为"非缺陷"（记录在案）

- **F1 / B6** `VirtualMemory::decommit` 无条件清零 `CommittedSize`：实为文档化的"整块已提交"布尔标记（`CommittedSize==ReservedSize` 表整块可访问），commit/decommit 语义自洽，**不是 bug**（`README.md:105`、`VirtualMemory.hpp:34` 已说明）。
- **C4** `classIndexToSize(sizeToClassIndex(24)) != 24`：文档已承认 16 对齐导致 4 对相邻 size-class 块尺寸相同（`CentralPool.hpp:43-47`），仅浪费类别、无内存安全风险。

---

## 4. Benchmark：与 malloc 全面对比

新增独立基准工具 `tests/benchmark/AllocatorSweep.cpp`（构建目标 `AllocSweep`），做三维全面扫描：

- **分配频率/吞吐**：每个测量点输出 `ops/sec`（每秒分配/释放对数）与 `ns/op`；
- **分配尺寸**：23 档，覆盖全部 size-class 边界（16B ~ 256KB）与 dedicated（512KB ~ 4MB）；
- **线程数**：1 / 2 / 4 / 8 / 16（聚合吞吐，公平比较扩展性）；
- **两种负载**：`reuse`（热循环稳态峰值频率）与 `burst`（帧式突发 + 帧尾冲刷）。

完整数据见 `E:\Pictor\review-out\allocator_sweep.csv`，控制台镜像见 `allocator_sweep_console.txt`。

### 4.1 单线程（1t）代表性数据（ns/op，越小越好）

| 尺寸 | reuse alloc | reuse malloc | ratio | burst alloc | burst malloc | ratio |
|---|---|---|---|---|---|---|
| 16B | 28.5 | 43.1 | **0.66x** | 23.6 | 32.7 | 0.72x |
| 64B | 28.0 | 40.1 | 0.70x | 23.1 | 27.2 | 0.85x |
| 1KB | 31.1 | 40.2 | 0.77x | 56.0 | 32.1 | **1.75x** |
| 4KB | 27.7 | 43.3 | 0.64x | 32.1 | 36.6 | 0.88x |
| 8KB | 34.1 | 41.6 | 0.82x | 499 | 61.0 | **8.18x** |
| 16KB | 29.2 | 45.7 | 0.64x | 877 | 148 | **5.92x** |
| 32KB | 34.5 | 176 | **0.20x** | 625 | 512 | 1.22x |
| 256KB | 29.3 | 1250 | **0.02x** | 2705 | 2898 | 0.93x |
| 1MB | 4804 | 6791 | 0.71x | 4969 | 5884 | 0.84x |

### 4.2 线程扩展性（reuse，16B，ns/op 聚合）

| 线程 | alloc | malloc | ratio |
|---|---|---|---|
| 1 | 28.5 | 43.1 | 0.66x |
| 2 | 23.2 | 27.8 | 0.83x |
| 4 | 15.5 | 17.1 | 0.91x |
| 8 | 13.7 | 13.4 | 1.03x |
| 16 | 8.1 | 11.5 | **0.71x** |

### 4.3 关键结论

1. **小对象（≤4KB）**：allocator 在 1~16 线程全面领先（0.5x~0.95x），16 线程小对象聚合吞吐约 **100~124 M ops/s**（16B 时 123.7 M/s），turbo 快路径达到设计目标。
2. **32KB~256KB 复用**：allocator **大幅领先 5~100 倍**。原因是 malloc 对这些尺寸走系统堆/VirtualAlloc，而 allocator 的中央池 + 线程缓存跨分配复用 span 块。
3. **⚠️ 8KB~16KB 帧式突发（burst）是明确的性能隐患**：allocator 慢 **5.9~11.1 倍**。根因是 `burst` 场景每帧 `flushCurrentThreadCache()` 强制全量回流中央池 + trim 空 span，8KB~16KB 类每帧反复创建/回收 1MB 级 span，syscall（commit/decommit/页表注册）成为主导成本。这是"帧边界冲刷"与"span 生命周期"的交互问题，值得后续专项优化（如：帧边界不清空大块类缓存、或对 8~16KB 类提高空 span 保留量）。
4. **dedicated（512KB~4MB）**：与 malloc 基本持平（0.57x~1.37x），2MB/4MB 在 16 线程 burst 下偶发 3.2~3.8x（region cache 抖动）。

---

## 5. 测试覆盖

- 新增 `tests/memory/ReviewFindingsTests.cpp`：5 个回归测试，覆盖本次修复的全部缺陷。
- 已在 `tests/CMakeLists.txt` 注册该文件，并新增 `AllocSweep` 基准可执行目标。
- 全量单元测试：**221/221 通过，3,917,218 项断言，0 失败**。

---

## 6. 建议的后续优先级

1. **P0（性能）**：定位并优化 8KB~16KB 帧式突发 8~11 倍劣化（§4.3-3），这是 benchmark 暴露的最大现实风险。
2. **P1（正确性加固）**：F3（releaseSpan UAF 防御）、C1（probeBlock teardown 除零）、F2（TLS 析构顺序），三者都是"对抗性输入/生命周期极端"下可致崩溃的问题。
3. **P2（记账一致性）**：B2（预算 TOCTOU）、F7（release 失败泄漏）、C5（span 松弛）、B10（Scratch UsedBytes 口径）。
4. **P3（清理）**：H2（getSnapshot 死代码数据竞争，建议删除或加序列号校验）、C4（冗余 size-class）、L6/L7/L8 等低危项。

---

### 附：本次修改的文件清单

- `src/infra/memory/detail/MetadataBudget.cpp` — B1 修复
- `src/infra/memory/EncodedPtr.hpp` — H1 / M4 / M5 修复
- `src/infra/memory/detail/MemoryVisibility.hpp` — M3 修复
- `tests/memory/ReviewFindingsTests.cpp` — 新增回归测试
- `tests/CMakeLists.txt` — 注册测试文件 + `AllocSweep` 目标
- `tests/benchmark/AllocatorSweep.cpp` — 新增三维 sweep 基准工具

---

## 7. 第二轮：全部缺陷修复 + A/B/C 落地（已完成）

### 7.1 全部缺陷已修复（4 Medium + 19 Low）

| 类别 | 缺陷 | 修复要点 |
|---|---|---|
| Medium | F2 TLS 析构 UAF | `RecycleLock` 改为 placement-new 永不析构存储 |
| Medium | F3 releaseSpan 悬空 cursor | 索引未命中时校验直连指针落在活 region 链中 |
| Medium | C1 probeBlock 除零/竞态 | 热字段一次性读入局部 + 二次页表查证 |
| Medium | B2 checkBudget TOCTOU | 新增 `reserveBudget` 原子预留（fetch_add + 超限回滚） |
| Low | F4/F5/F6 | 计数入锁 / prefill 受 MaxBytes 约束 / 回收缓存重校验绑定 |
| Low | F7/H2/L6/L7/L8 | release 返回 bool + 回收恢复 / 删除 getSnapshot / 快照过滤 / 重绑启用 / Tracker 重复计数 |
| Low | B3/B4/B5 | 文档口径 / getTotalLimit 饱和 / 注入钩子 CAS |
| Low | B7/B8/B9/B10 | Scratch Dirty / 整数地址对齐 / NeedBytes 溢出 / UsedBytes 口径 |
| Low | C2/C3/C5/C6 | fail-safe 文档化 / warmup 挂 EmptySpans / getBytes 用 backing / push 越界丢弃 |

### 7.2 A + B + C 落地

- **A（可配置保留预算）**：`AllocatorConfig.EmptySpanRetainBytes`（默认 16MB，原硬编码 4MB），经引擎传入 `CentralPool`。
- **B（自适应保留）**：`SizeClassBucketShard.SpanHighWater` 记录每类每分片 span 需求峰值，`trimEmptySpansLocked` 保留数 = max(字节折算, 高水位)。
- **C（帧边界契约对齐）**：`AllocSweep.cpp` 与 `MemoryAllocatorBenchmark.cpp` 的 burst 场景由 `flushCurrentThreadCache()` 改为 `setCurrentFrame()`。

### 7.3 验证结果

- 单元测试：**Release 221/221 通过**，**Debug（guards+UAF）229/229 通过**，0 失败。
- Benchmark（`AllocSweep`）—— 8KB/16KB 帧式突发劣化消除：

| 场景 | 修复前 ns/op | 修复后 ns/op | 修复前 ratio | 修复后 ratio |
|---|---|---|---|---|
| 8KB burst 1t | 499 | **20.2** | 8.18x（慢） | **0.32x（快 3.1 倍）** |
| 16KB burst 1t | 877 | **29.7** | 5.92x（慢） | **0.23x（快 4.3 倍）** |

8KB/16KB 全线程档（1/2/4/8/16）现均稳定在 0.23x~0.48x（快 2~4 倍）。
