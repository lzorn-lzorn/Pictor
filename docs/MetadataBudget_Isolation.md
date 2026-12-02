# 元数据预算与自举隔离 (MetadataBudget)

> 统一"元数据预算"概念并隔离监控: span 池、dedicated 节点、页表、region
> cursor、线程缓存、tracker 映射等**所有**分配器元数据都从同一个受预算约束、
> 可计账、与游戏堆隔离的来源分配, 避免元数据吃掉游戏内存。

## 1. 背景与问题

历史上元数据有两个来源, 各有一个缺口:

| 来源 | 缺口 |
|---|---|
| `BootstrapArena`(span 池/dedicated 节点/页表/线程缓存) | 单调、永不回收、无预算、不计账 —— 长跑进程里隐形蚕食内存 |
| 系统 new(tracker 映射/时间线/问题/观察者映射) | 经被替换的全局 new 重入引擎(靠抑制计数打补丁)、与游戏堆竞争、随活块数无界增长 |

本模块把两者统一收口到 `MetadataBudget`, 并补齐预算、隔离、有界化与回缩。

## 2. 架构

```
MetadataBudget (infra::mem, detail/MetadataBudget.{hpp,cpp})
 ├─ 模式:
 │    AccountingOnly  —— 直通 BootstrapArena, 仅按类别记账(P0, 与旧行为一致)
 │    Enforced        —— 自有 chunk arena, 硬预算拒绝(P1+, 引擎启动时配置)
 ├─ 类别(EMetadataCategory): 每类别独立 Used/Peak/Limit/ChunkCount/BulkCount
 │    Core:    SpanPool/PageTableL2/DedicatedNode/DedicatedMapNode/
 │             RegionCursor/RegionIndex/ThreadCache
 │    Observer: EventBus/TrackerActive/TrackerFreed/TrackerTimeline/
 │             TrackerIssues/LeakDetector/StatsObserver/ReportScratch
 ├─ 两类分配:
 │    acquire/release        通用元数据(容器节点/小块书) → 共享 bump arena,
 │                           单调但受硬预算约束
 │    acquireChunk/releaseChunk 大块池元数据(span 池 chunk/dedicated 节点
 │                           chunk/页表 L2/region cursor) → 独占
 │                           VirtualRegion, 可整块归还系统(P4)
 └─ 隔离: 内部分配只经 BootstrapArena 或直接 VirtualMemory, 绝不经过
    operator new / 引擎管线 / 事件总线
```

监控侧(P2/P3)经 `ObserverAllocator`(MemoryCommon.hpp)接入: 分配/释放全程
持 `EventEmitScope` 护栏, 元数据分配即使在事件发射之外发生也不进事件总线,
杜绝 tracker 自观测与持分片锁时的重入死锁。

## 3. 交付内容(P0~P5)

### P0/P1 — 预算核心与迁移
- `MetadataBudget`(预算检查/无锁 CAS bump/慢路径扩容/OOM 注入测试钩子)。
- 六处核心元数据迁移到预算:
  - span 对象池 `CentralPool::growSpanPoolLocked`;
  - 页表 L2 `PageToSpanTable::entryFor`(竞争失败方的冗余 2MB 直接归还);
  - `PageAllocator` 的 `Shard[]` 数组与 `RegionCursor`;
  - 每线程 `ThreadCache` 对象;
  - `DedicatedMapNodePool` 64B 槽与 map 桶数组;
  - `DedicatedAllocationNode` 节点 chunk(节点数组 + chunk 头同驻一个 region)。
- 配置经 `AllocatorConfig::MetadataCoreBudgetBytes / MetadataObserverBudgetBytes /
  MetadataBudgetEnforced` 由引擎 `configureBeforeFirstUse` 下发。

### P2 — 监控隔离
- `ObserverAllocator<T, Category>`(MemoryCommon.hpp)。
- 迁移: `MemoryTracker` 各 shard 的存活/已释放映射、时间线、问题、payload
  字符串; `MemoryLeakDetectorObserver` 与 `MemoryStatisticsObserver` 的映射;
  `MemoryEventBus` 的快照与 `ObserverEntry`(经 `allocate_shared`)。

### P3 — 有界化降级
- **存活映射 count-only**: `MemoryTracker::setActiveAllocationSoftLimitBytes`
  (默认 8MB)。超过后该 shard 清空逐块明细、只维护计数与字节统计; 统计口径
  继续精确(引擎事件携带真实尺寸), 双重释放/不匹配检测随明细一并放弃,
  报告以 `countOnlyActiveAllocations` 显式标记。
- **问题上限**: `MemoryTracker::setIssuesSoftLimit`(默认 4096), 超限丢最旧。
- 时间线(`MaxTimelineEntries`)与已释放历史(`FreedHistoryLimit`)沿用既有软限。

### P4 — 整块回缩
- `MetadataBudget::acquireChunk/releaseChunk`: 池元数据走独占 region, 空闲率
  100% 的 chunk 整块 decommit + 归还系统。
- span 对象池缩容 `CentralPool::shrinkSpanPool()`(逐 chunk 空闲计数,
  全空闲时从全部自由链摘除后归还);
- dedicated 节点池缩容 `shrinkDedicatedNodePools()`(不变量: 节点一经释放
  必回到属主 chunk 的分片, 空闲计数精确);
- 页分配器空 region 回收 `PageAllocator::detachRegionLocked`(region 内无外借
  span 且空闲集合覆盖整 region 时回收; 每 shard 至少保留一个防抖动)。
- 触发点: `flushDeferredFrees()`(帧边界/确定性释放点)在块全部回流中央池后
  调用上述缩容。

### P5 — 统计遥测
- `AllocatorFacade::getMetadataBudgetStats()`;
- `AllocatorRuntimeStatsSnapshot::MetadataBudget`(并入 `getRuntimeStats()`);
- tracker 报告新增 `metadataBudget` 段与 `countOnlyActiveAllocations` 字段。

## 4. 关键契约

- **记账口径 = 请求字节**(不含对齐 padding), 保证 `MetadataAllocator::deallocate
  (Count*sizeof(Ty))` 与分配侧严格对称; padding 属内部碎片, 由
  `ChunkCount*ChunkBytes` 与 `VirtualMemory::getStatistics` 呈现。
- **releaseChunk 句柄可内嵌于待归还 region**: 实现先把 `Base/Bytes` 拷贝到
  局部再 unmap, 调用方(如 `DedicatedAllocationNodeChunk::Memory`)不必持有副本。
- **acquireChunk 对齐上限 = 系统页大小**(reserve 返回页对齐基址)。
- **bump arena 单调不回缩**: 受硬预算约束; 需要回缩的池元数据一律用
  acquireChunk。预算拒绝语义: `acquire` 返回 nullptr(调用方失败关闭),
  `MetadataAllocator` 抛 `bad_alloc`。
- **ThreadCache 元数据 OOM**: 预算耗尽时维持既有 assert+abort 语义(核心
  元数据枯竭本身即进程级失败)。
- 预算在引擎首次构造时按 `AllocatorConfig` 关闭配置; `configure` 晚调用与
  非法配置返回 false。

## 5. 验证

- 新增 `tests/memory/MetadataBudgetTests.cpp`(10 用例): 记账对称、整块
  region 闭环、门面统计、STL 适配器、观测隔离(监控元数据不进游戏内存统计)、
  OOM 注入失败关闭(测试钩子构建)、dedicated/span 池缩容、页分配器空 region
  回收、tracker count-only 降级(守卫构建)。
- 全量套件: Debug(guards+UAF, 钩子开) 213/213, Release(钩子开) 205/205,
  Release(默认配置) 204/204, 零失败。
- TSan(全局替换关闭, 与仓库既有 TSan 协议一致): 本功能路径
  (`--filter Metadata` 与多线程 churn)0 告警; 全量 Memory 过滤下存在一处
  **既有**告警 —— `probeBlock` 无锁读取与 `MemSpan::reset()` 的
  描述符复用竞争(本功能未触碰该协议, 见 `docs/Memory_CodeReview.md`
  "span 描述符复用缺少读者保护"一节, 建议另行修复)。
- 测试钩子经 CMake `PICTOR_MEM_METADATA_TEST_HOOKS` 以 PUBLIC 定义传给库与
  测试, 保证头文件 `#if` 门控的 ODR 一致。

## 6. 已知边界与后续

- 页表 L2 chunk(2MB)随"被触碰的地址空间"增长, 运行期不回缩(地址空间一经
  触碰难以安全回收), 由核心预算约束总量。
- tracker 报告冲刷(`getReport/flushToFile`)的瞬态缓冲仍走默认分配器
  (低频、离开热路径; 已由 HookSuppressionScope 抑制自观测)。
- `ReportScratch` 类别已预留, 供后续把报告瞬态缓冲纳入预算。
