# infra/memory — CPU 内存子系统设计文档
## 定位与分层边界

本模块是 Pictor 引擎的 **CPU 侧内存基础设施**，维持三层边界：

```
平台页后端  →  通用 CPU 堆  →  按生命周期的资源
(VirtualMemory)  (AllocatorFacade)  (Transient/Persistent 路由 + ScratchAllocator 帧内存)
```

- **通用堆**：多线程、TLS 快路径、分片慢路径；小对象走 size-class 机器，大对象走 dedicated region；不是端到端 lock-free，不承诺有界延迟。
- **ScratchAllocator**：每线程双缓冲 bump 帧分配器，帧内临时、帧尾整体回收；是挂在 `PageAllocator` 之上的**独立旁路**，完全不过 size class。
- **元数据与游戏堆严格隔离**：分配器自身的全部元数据经 `MetadataBudget`（Enforced 走自有 chunk arena / `VirtualMemory`，AccountingOnly 直通 `BootstrapArena`），**绝不经过 operator new / 引擎管线 / 事件总线**，保证全局 new 被替换后无自递归。

---

## 2. 总体架构

```
┌──────────────────────────────────────────────────────────────────────────┐
│ L6  外部入口/适配器                                                      │
│   AllocatorFacade · EngineAllocator<T> · EngineMemoryResource            │
│   ◆ ScratchAllocator（帧分配器门面, 与 AllocatorFacade 平级）           │
│   StandardNewDelete.cpp（全局 operator new/delete 覆盖, opt-in）        │
└───────┬──────────────────────────────┬───────────────────────────────────┘
        │ 转发到引擎                     │ ◆ ①溢出大块(打 ScratchResourceId tag)
        ▼                               │    回退通用堆
┌───────────────────────────────────────▼───────────────────────────────────┐
│ L5  管线编排引擎                                                        │
│   MemoryAllocatorEngine（单例）· AllocationContext/Descriptor/Layout     │
│   /Metadata/Runtime · AllocationLifetime · MemoryEvent                   │
│   内部: DedicatedAllocation(Shard/Node/Pool) · QuarantineShard           │
│        · DedicatedRegionCacheBucket · SmallBlockQuarantineEntry          │
└───────┬───────────────────────┬───────────────────────┬───────────────────┘
        │ 小对象(≤256KB)        │ 大对象(dedicated)      │ 页级
┌───────▼──────────┐  ┌─────────▼────────────┐  ┌────────▼───────────────────┐
│ L4  ThreadCache  │  │ L3  CentralPool      │  │ L2  PageAllocator         │
│  (每线程 TLS)    │  │  (56 个 size class)   │  │  (页分片 bump)            │
│  FreeList[56]    │  │  MemSpan · FreeList   │  │  RegionCursor · Shard     │
│  DeferredList[56]│  │  PageToSpanTable      │  │  RadixTreeMap(RegionIndex)│
│                  │  │  SizeClassBucketShard │  │                           │
└───────┬──────────┘  └─────────┬────────────┘  └────┬──────────────────────┘
        └─────────────┬──────────┴─────────────────────┘
                      │ 页级大块(acquireSpan / releaseSpan)
                      │                    ▲
                      │                    │ ◆ ②slab(页级, 不过 size class)
┌─────────────────────▼────────────────────┴────────────────────────────────┐
│ L1  VirtualMemory（OS 后端）                                             │
│   VirtualRegion · PageSpan · reserve/commit/decommit/release             │
└─────────────────────┬─────────────────────────────────────────────────────┘
                      │ 元数据内存(两种来源, 见 §3.2)
┌─────────────────────▼─────────────────────────────────────────────────────┐
│ L0  BootstrapArena / BootstrapAllocator<T>（单调, 永不 free）            │
│ L0.5 MetadataBudget（统一元数据预算/记账, 自举隔离）                     │
└───────────────────────────────────────────────────────────────────────────┘

横切观测层（所有层都可能触发, ScratchAllocator 同样复用）:
  MemoryEventBus · MemoryStatisticsObserver · MemoryLeakDetectorObserver
  · MemoryTracker · MemoryBench · SpinLock · EventEmitScope
```

> **两条分配路径**：通用小对象路径 `Facade → Engine → ThreadCache → CentralPool → PageAllocator → VM`；Scratch 路径 `ScratchAllocator → PageAllocator(直接供页) + AllocatorFacade(溢出兜底)`。Scratch 路径**完全绕过** `SizeClasses / CentralPool / MemSpan / FreeList / PageToSpanTable / ThreadCache`。

---

## 3. 层级与模块详解

### 3.1 L0 自举层 — BootstrapArena

文件: [detail/BootstrapAllocator.hpp](detail/BootstrapAllocator.hpp) / [detail/BootstrapAllocator.cpp](detail/BootstrapAllocator.cpp)

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `BootstrapArena` | 单调 bump 分配器，为**元数据**提供永不归还的内存；默认 chunk 1 MiB（`DefaultChunkBytes`），最小 64 KiB | `Chunk{Data,Capacity,Next,Offset(atomic)}` 链表；`allocate(Size,Align)` 无锁 CAS bump + `GrowMutex` 慢路径扩容；`deallocate` 是 no-op |
| `BootstrapAllocator<T>` | `BootstrapArena` 的 STL allocator 适配器 | `deallocate` no-op；供容器把内部节点路由进自举内存 |

**关系**：是 `MetadataBudget` AccountingOnly 模式的底层来源；`ScratchAllocator` 的 `ScratchSlab` 元数据对象也直接取自这里。**分配器不依赖自己提供的堆**是全局 new 替换后仍可自举的关键。

### 3.2 L0.5 元数据预算 — MetadataBudget

文件: [detail/MetadataBudget.hpp](detail/MetadataBudget.hpp) / [detail/MetadataBudget.cpp](detail/MetadataBudget.cpp)

统一"元数据预算"概念：**所有分配器元数据（span 池 / dedicated 节点 / 页表 / region cursor / 线程缓存 / tracker 映射）都从本预算分配与记账，与游戏堆严格隔离**。

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `EMetadataCategory` | 记账类别（逐类 Used/Peak/Limit） | `SpanPool, PageTableL2, DedicatedNode, DedicatedMapNode, RegionCursor, RegionIndex, ThreadCache, EventBus, TrackerActive, TrackerFreed, TrackerTimeline, TrackerIssues, LeakDetector, StatsObserver, ReportScratch` |
| `EMetadataTier` | 分层：`Core`（正确性必需，硬预算）/ `Observer`（可降级，软预算） | 由 `metadataCategoryTier(Cat)` 映射 |
| `EMetadataBudgetMode` | `AccountingOnly`（P0：直通 BootstrapArena + 记账）/ `Enforced`（P1：自有 chunk arena + 超预算硬拒绝） | 引擎启动按 `AllocatorConfig.MetadataBudgetEnforced` 配置 |
| `MetadataBudgetConfig` | 预算配置：核心/监控总预算、每类独立上限、chunk 大小 | 由 `AllocatorConfig.Metadata*` 派生，`configureBeforeFirstUse` 下发 |
| `MetadataBudgetStats` | 统计快照：总量 + 逐类 Used/Peak/Limit/ChunkCount/BulkCount | 供 HUD/报告与游戏内存分账 |
| `MetadataChunk` | 整块元数据内存句柄（`{Base,Bytes}`） | `acquireChunk` 返回 / `releaseChunk` 收回（Enforced 下是独占 `VirtualRegion`） |
| `MetadataBudget` | 唯一分配/记账入口 | `acquire(Cat,Size,Align)`/`release(Cat,Ptr,Size)`（共享 bump arena，单调）；`acquireChunk`/`releaseChunk`（大块池元数据，可整块回缩）；`accountAllocation/accountDeallocation`（P0 插桩）；每类独立缓存行 `CategoryCell` |
| `MetadataAllocator<Ty,Category>` | 容器分配器适配器 | 把任意容器的节点/缓冲路由进 `MetadataBudget`；带 `rebind`，`is_always_equal` |

**关系**：`PageToSpanTable` 的 L2 chunk、`CentralPool` 的 span 池 chunk、`PageAllocator` 的 `Shard[]` 与 `RegionCursor`、`ThreadCache` 对象、engine 的 `DedicatedMapNodePool` 与观察者容器都从它分配。P4 对象池缩容（`CentralPool::shrinkSpanPool`）与空 region 回收（`PageAllocator::detachRegionLocked`）经 `releaseChunk` 整块归还。

### 3.3 L1 虚拟内存后端 — VirtualMemory

文件: [detail/VirtualMemory.hpp](detail/VirtualMemory.hpp) / [detail/VirtualMemory.cpp](detail/VirtualMemory.cpp)

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `VirtualMemory` | 静态 OS 后端：地址空间保留/提交/回收；页大小；统计；有界后端事件队列 | `reserve`(不提交物理页)、`commit`、`decommit`、`release`、`reserveAndCommit`(一步)；`getSystemPageSize/getHugePageSize`；`bindEventBus/tryPopBackendEvent`(容量 1024 的有界队列)；`getStatistics`(成功操作累计 + LiveReservedBytes + DroppedEvents) |
| `VirtualRegion` | 一段保留地址区间 | `Base, ReservedSize, PageSize, CommittedSize(atomic), NumaNode, HugePage`；`CommittedSize==ReservedSize` 表示已知整块可访问；重叠区间/release 需调用方同步 |
| `PageSpan` | **不拥有内存**的页级句柄 | `Base, PageCount, PageSize, OwnerRegion(void*), OwnerRegionId`；`isValid()/getBytes()`；释放侧经 `OwnerRegion` 直连属主（不依赖索引反查） |

### 3.4 L2 页分配器 — PageAllocator

文件: [detail/PageAllocator.hpp](detail/PageAllocator.hpp) / [detail/PageAllocator.cpp](detail/PageAllocator.cpp)

从 `VirtualMemory` 按线程哈希分片切出连续 `PageSpan`；分片数 = `max(1, min(硬件线程×2, 64))`（硬件线程数未知时取 8）。

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `PageAllocator` | 页级分配：`acquireSpan(PageCount)` / `releaseSpan(Span)` | 持有 `Shards[]`（数组本身来自 `MetadataBudget`，句柄 `ShardsMemory`）；`PageSize` 取自系统页大小 |
| `RegionCursor` | 一个 `VirtualRegion` 的**分配控制块**：把"这块地址空间怎么按页切"的全部可变状态打包 | `Region, RegionId, ReservedPages, NextPage`(页级 bump 游标), `Next`(region 链表), `OutstandingSpans(atomic)`(外借 span 数), `CursorMemory(MetadataChunk)`, `FreeSpans`(升序空闲 span 集合, `MetadataAllocator<PageSpan, RegionCursor>`) |
| `Shard` | 可竞争状态的一份独立副本（region 链/空闲 span/索引/bump 缓存/采样计数器各一份） | `Mutex(SpinLock), RegionsHead, RegionIndex, NextRegionId, DecommitCounter, LastBumpCursor` |
| `RadixTreeMap` | 三层基数树 map（无 hash、无分支预测失败、定长节点池） | 此处实例化 `RadixTreeMap<uint64_t, RegionCursor*, 0, 8, 8, 8, 16, 32>`：24 位键空间，每 shard 最多 16 个 L1 / 32 个 L2 节点，作 `RegionId → RegionCursor*` 索引 |
| `RegionIndexPoolStats` | RegionIndex 容量/用量统计 | 供 HUD 遥测 |

`acquireSpan` 三条路径（**元数据在锁内、commit syscall 在锁外**）：
1. 空闲 span 命中（大 span 头部拆分）；
2. 既有 region bump（先试 `LastBumpCursor` 缓存，耗尽回退全扫描）；
3. 新建 region（reserve 锁外 + 头插链表 + 索引注册），commit 失败按来源回滚。
`releaseSpan`：经 `Span.OwnerRegion` 直连属主；采样 decommit（小 span 1/8、大 span 1/2）在锁外；与相邻空闲 span coalesce。P4：`OutstandingSpans==0` 且空闲 span 覆盖整 region 时 `detachRegionLocked` 整块回收（游标析构与 VM 释放在锁外）。

### 3.5 L3 中央池 — CentralPool

文件: [detail/CentralPool.hpp](detail/CentralPool.hpp) / [detail/CentralPool.cpp](detail/CentralPool.cpp)

小对象（≤ 256 KB）的 size-class 机器：块由 span 切出，span 由页分配器供页。

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `SizeClasses`（56 级：8B→256KB） | 静态 size-class 表 | `ClassQuantum=8`；`SmallBlockAlignment=16`（统一 16 对齐让 align≤16 请求全走 TLS 快路径）；`MaxSmallAllocation=256KB` |
| `SizeClassLookup` / `sizeToClassIndex` / `classIndexToSize` | O(1) 尺寸→class 查表（constexpr 常量初始化，避免静态初始化顺序问题） | — |
| `SizeClass` | 每类静态元数据 | `BlockSize, BlocksPerSpan, PagesPerSpan` |
| `SizeClassBucket` / `SizeClassBucketShard` | 每 class × 每 shard（≤64）的 span 状态机 | shard 内 `PartialSpans` / `EmptySpans` 侵入链表 + `EmptySpanCount`，各自一把 `SpinLock` |
| `CentralPool` | 中央调度：`fetchBatch`(供 ThreadCache 补货)、`returnBatch`(归还)、`stealBlocks`(跨 shard 偷块)、`probeBlock`(指针→span 反查)、`warmupClass`、`shrinkSpanPool`(P4 池缩容) | 持有 `PageAllocator*`、`Classes[]`、`Buckets[]`、`SpanIndexMutex(shared_mutex)`、`PageTable`、`SpanStorageMutex`、`SpanFreeList`、`SpanClassFreeLists[]`、`SpanPoolChunks` |
| `MemSpan` | span 元数据 + 侵入式空闲块链，Full/Partial/Empty 状态机 | 热字段首条缓存行 `FreeList, FreeBlocks, TotalBlocks, BlockSize`；中频 `SizeClassIndex, BucketShardIndex, StateFlags, Released`；冷字段 `SpanBase, BackingSpan`；侵入链 `Next/Prev`(桶链表) + `PoolNext`(对象池) |
| `FreeList` | 侵入式单链表（**复用块首 8 字节**存 next），无额外内存开销 | `Head, Count, MaxCount`；同时被 ThreadCache（每 class）与 MemSpan 使用 |
| `PageToSpanTable` | 两级页表 `页地址 → MemSpan*`：查找 = 2 次 acquire load，**无锁**；注册/反注册逐页 release store | `Level1[2^18]`(2MB .bss) → `Chunk`(每 2^18 页一个，2MB，来自 `MetadataBudget::acquireChunk`)；`registerPage/unregisterPage/lookup` |
| `BlockProbe` | `probeBlock` 反查结果 | `Valid, SizeClassIndex, BlockSize, RawPtr, UserOffset` —— 释放路径"不信任调用方尺寸"的依据 |
| `SpanPoolChunkRecord` | P4：span 对象池 chunk 记录 | `Base, SpanCount, Memory(MetadataChunk), FreeCount`；`SpanPoolChunks` 用 `MetadataAllocator<..., SpanPool>` |

### 3.6 L4 线程缓存 — ThreadCache

文件: [detail/ThreadCache.hpp](detail/ThreadCache.hpp) / [detail/ThreadCache.cpp](detail/ThreadCache.cpp)

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `ThreadCache` | 每线程私有小块缓存，**命中零共享竞争**；释放先入本地 freelist，超预算 spill 到 deferred，再按批量回流中央池 | `FreeLists[56](FreeList)`、`DeferredLists[56](DeferredFreeList)`、`CurrentBytes/DeferredBytes/MaxBytes/DeferredBudgetBytes`、`RefillBatch`；`allocate/deallocate/onIdle/flushAll/prefill`；`RecycleNext`(线程退出后对象复用) |
| `DeferredFreeList` | 每 class 的次级溢出缓冲（`Head`） | 避免每次溢出直接打中央池锁 |
| `ThreadCacheAllocation` | 分配结果 | `{Block, Hit, FromCentral}` |
| `ThreadCacheRegistry` | TLS 注册表：`bind`(绑定中央池/配置)、`self`(惰性创建)、`tryGet`、`onThreadExit/onThreadIdle` | `ThreadLocalSlot`(非平凡析构，线程死亡时回收)、`RecycleList`(缓存对象复用链)；缓存对象来自 `MetadataBudget`(类别 `ThreadCache`)，**避免"创建线程缓存→分配器→创建线程缓存"自递归** |

热路径 `self()` 只有一次 TLS 读；预算/trim/drain 常量（`ThreadCacheMinBytesPerClass` 等）控制"帧边界不清空工作集、热路径排水批次数有上限"。

### 3.7 L5 管线编排引擎 — MemoryAllocatorEngine

文件: [detail/MemoryAllocEngine.hpp](detail/MemoryAllocEngine.hpp) / [detail/MemoryAllocEngine.cpp](detail/MemoryAllocEngine.cpp)

单例编排器，串起"校验→布局→分配→初始化→事件广播"各阶段；持有 `PageAllocator / CentralPool / EventBus / CurrentFrame` 及 dedicated/quarantine 分片。单例经静态存储 placement new 构造（不走全局 new）。

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `MemoryAllocatorEngine` | 管线编排 + 单例 | `allocateWithLifetime<Lifetime>` 模板入口（含 **turbo 直通快路径**：Release、无观察者、对齐≤16、小对象、非 Persistent 时完全绕过管线直走线程缓存）；`deallocateWithLifetime` 释放侧同样先 turbo（但仍经 `probeBlock` 页表反查，不信任调用方尺寸） |
| `AllocationContext` | 一次分配/释放的全程上下文 | 组合 `Descriptor / Layout / Metadata / Runtime / Result / Stage` |
| `AllocationDescriptor` | 请求描述 | `Size, Alignment, IsZeroMemory, IsNoThrow, FrameIndex, ResourceId` |
| `AllocationLayout` | 布局结果 | `RequestedSize, TotalSize, HeaderSize, FrontGuard/BackGuard, UserOffset, BlockSize, SizeClassIndex, IsSmallAllocation, LayoutWasCorrected` |
| `AllocationMetadata` / `AllocationRuntime` / `AllocationResult` | 观测元数据 / 运行期来源标记 / 结果 | `AllocationId/StackId/ThreadId/ResourceId/ArenaId/Timestamp/FrameIndex`；`RawPtr/UserPtr/InternalHandle/IsFrom*`；`IsSuccess/ErrorCode` |
| `AllocationLifetime` | 生命周期路由提示 | `Default / Transient / Persistent`（仅为提示，不影响正确性） |
| `DebugHeader` | 调试守卫头（guards 构建） | `Magic("PMEM"), AllocationId, RequestedSize, RequestedAlignment, SizeClassIndex, Front/BackGuardBytes` |
| `DedicatedAllocation` / `DedicatedAllocationNode` / `DedicatedAllocationShard` | **大对象(>256KB/高对齐)** 路径：每分配独占 region + 按指针反查表 | shard 内 `unordered_map<uintptr_t, Node*>` 用 `DedicatedMapAllocator`（节点池来自 `MetadataBudget`），`ActiveCount` 免锁统计 |
| `DedicatedMapNodePool` / `DedicatedMapAllocator<T>` | dedicated map 节点池（64B 槽 × 512/块，16 分片） | 消除大对象高 churn 时系统分配器竞争 |
| `DedicatedRegionCacheBucket` | 大对象 region 缓存（64 桶 × 64 条目，线性探测 4） | Default/Transient 复用，Persistent 不参与；省 reserve+commit/release 成对 syscall |
| `QuarantineShard` / `SmallBlockQuarantineEntry` | UAF 延迟释放队列 | `MPMCQueue<Entry,1024>` + `Bytes`；≤64 分片；字节预算/条目上限控制排水 |
| `CurrentFrame` | 当前帧号（`std::atomic<uint32_t>`） | `setCurrentFrame` **只记录帧号并顺带排空 VM 后端事件**，不清空线程缓存；分配元数据 `FrameIndex` 默认取它 |

### 3.8 L6 门面与适配器 — AllocatorFacade

文件: [MemoryAllocator.hpp](MemoryAllocator.hpp)

| 结构 | 作用 |
|---|---|
| `AllocatorFacade` | 统一静态门面：`allocate/deallocate/reallocate`（含生命周期变体、nothrow、`deallocateUnknown`、`getAllocationUsableSize`）；`setCurrentFrame/getCurrentFrame`；`prewarm/warmup/warmupThreadCache`；`bind/unbindObserver`；内部系统封装（`VirtualMemory` reserve/commit/decommit/release、`acquirePages/releasePages`、`getCentralPoolStats`、`flushCurrentThreadCache`、`trackMemoryEvent/flushMemoryTrackerReport`、`getMetadataBudgetStats`） |
| `EngineAllocator<T>` | STL 容器分配器适配器（`is_always_equal`、`allocate_at_least`、溢出防护） |
| `EngineMemoryResource` | `std::pmr::memory_resource` 适配器（仅同类型判等） |
| `StandardNewDelete.cpp` | 全局 `operator new/delete` 覆盖（opt-in）：sized delete→`deallocate`，无尺寸→`deallocateUnknown`，对齐/nothrow 变体全量覆盖；由 `EnsureStandardNewDeleteLinked()` 强制链接 |

### 3.9 Scratch 帧分配器（独立旁路）

文件: [ScratchAllocator.hpp](ScratchAllocator.hpp) / [detail/ScratchAllocator.hpp](detail/ScratchAllocator.hpp) / [detail/ScratchAllocator.cpp](detail/ScratchAllocator.cpp)

**每线程双缓冲（A/B）bump 帧分配器**：热路径零锁零原子；slab 直接 `PageAllocator` 供页（不过 size class）；大块溢出通用堆并打 tag。设计要点：

- **线程亲和**：`ScratchThreadState` 为 TLS，分配只在分配线程内有效；
- **scratch 重入**：`mark()/release()` 嵌套 LIFO 回卷；
- **帧尾仍被引用块自然存活**：`reset()` 只回收**非活跃**缓冲，双缓冲给一帧宽限期；
- **`setCurrentFrame` 与 `reset` 解耦**：帧号只打 tag，回收时机由帧驱动按 GPU fence 决定。

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `ScratchAllocatorConfig` | 配置 | `SlabBytes=4MB, MaxBumpAllocation=1MB, MaxRetainedSlabBytes=64MB` |
| `ScratchStats` | 统计快照 | `ActiveUsedBytes/PeakBytes/SlabCount/OverflowCount/OverflowBytes/Retained*` |
| `ScratchAllocator` | 门面 | `configure/getConfig`；`setCurrentFrame/getCurrentFrame/beginFrame(=swap+setFrame)/swap/reset`；`allocate/allocateZeroed/allocateObject/allocateArray`；`mark/release`；`onThreadExit`；`getStats` |
| `Mark` | 不透明回卷句柄 | `{Slab, Offset, OverflowHead, FrameId, Active}`；同帧同缓冲、严格 LIFO |
| `ScratchOverflowBlock` | 溢出块侵入头（唯一带 per-block 元数据的慢路径） | `Next(复用块首), Size, Alignment, UserOffset, FrameIndex, Magic(0x5CA7)`；由 `allocateTransient(..., ScratchResourceId=0xFFFFFF00)` 分配 |
| `ScratchSlab` | 页级 slab（bump 单元） | `Next(帧内链)/PoolNext(空闲池链), Base/Bump/End, Capacity, Backing(PageSpan)` |
| `ScratchFrame` | 一帧缓冲 | `SlabsHead/Tail + OverflowHead/Tail + UsedBytes/PeakBytes/OverflowCount/OverflowBytes` |
| `ScratchThreadState` | TLS 状态 | `Frames[2] + Active + Dirty + FreeSlabs/FreeSlabCount/RetainedSlabBytes` |

`allocate` 路由：`Size ≤ MaxBumpAllocation && Alignment ≤ 页大小` → bump（放不下则 `growSlab` 取新 slab）；否则 → 溢出（`allocateTransient` + 头插溢出链）。`reset`：非活跃缓冲的 slab 归还空闲池（超预算 `releasePages` 成"空壳"）+ 溢出块逐块 `deallocateTransient`。

### 3.9b 内存安全加固（H2，全部 opt-in）

文件: [detail/MemoryCommon.hpp](detail/MemoryCommon.hpp)（`SecurityContext`/`GuardPageMode`/`HeapIntegrityReport`）、[detail/FreeList.hpp](detail/FreeList.hpp)、[EncodedPtr.hpp](EncodedPtr.hpp)；编译开关见 §7。三项能力全部编译期门控、Release 默认零开销：

| 能力 | 开关 | 原理 | 入口 |
|---|---|---|---|
| 随机盐 canary | `PICTOR_MEM_RANDOM_CANARY` | 每进程 64-bit 盐 + 每分配 AllocationId 派生守卫 word（`word‖~word`）与投毒字节；`DebugHeader.Canary` 存根值，校验侧重派生比对可检出 AllocationId 篡改 | 引擎 `initializeLayout/destroyLayout/guardsIntact/isQuarantinePatternIntact` |
| 页级 guard page | `PICTOR_MEM_GUARD_PAGES` | 显式 `AllocationFlagGuardPage` 或 `GuardPageMode::Dedicated`：已提交用户区两侧各一页 `PROT_NONE`，越界在发生瞬间 SIGSEGV；区域不进 region cache | `AllocatorFacade::allocateGuarded`、引擎 `tryAllocateGuardedRegion` |
| 内部指针编码 | `PICTOR_MEM_POINTER_ENCODING` | 空闲块内嵌 next 指针 = `value ^ (Salt ^ mix(块地址))`（XOR 对合），freelist 被写坏后 pop 解码出非法地址被归属校验截获 | `obfuscateBlockLink`（FreeList/MemSpan/CentralPool 全链路口径一致） |
| 托管编码指针 | 同 `PICTOR_MEM_POINTER_ENCODING` | 句柄式 `EncodedPtr<T>`：用户持编码句柄，decode 才得真实地址；**不可接全局 operator new** | `makeEncoded/allocateEncoded/releaseEncoded` |
| 堆一致性校验 | 无开关（离线 API） | quiescent 点调用：遍历 span 池/bucket 链表/freelist 链（环/重复/越界/计数）、dedicated 分片、quarantine、元数据预算；Full 模式加检在用块 header/守卫 | `AllocatorFacade::checkHeapIntegrity(HeapCheckMode)` |

`checkHeapIntegrity` 约定：内部先 `flushDeferredFrees()`；**必须在无并发分配/释放的 quiescent 点调用**（多线程引擎应先让全部 worker 冲刷 TLS 缓存与 quarantine），报告有界（最多 64 条 issue，固定缓冲不经引擎堆分配）。

### 3.10 横切观测层

文件: [detail/MemoryCommon.hpp](detail/MemoryCommon.hpp) / [detail/MemoryVisibility.hpp](detail/MemoryVisibility.hpp) / [detail/MemoryVisibility.cpp](detail/MemoryVisibility.cpp) / [detail/MemoryBench.hpp](detail/MemoryBench.hpp)

| 结构 | 作用 | 关键成员 / 关系 |
|---|---|---|
| `MemoryEvent` / `MemoryEventType` | 事件与类型 | `Allocate, Deallocate, Reallocate, Reserve, Commit, Decommit, Release, ThreadCacheHit/Miss, CentralFetch/Return, PageAllocate/PageFree, GuardCorruption, UseAfterFree, DoubleFree, ValidationError` |
| `MemoryEventBus` | 观察者绑定 + 广播 | 快照复制（`shared_ptr<const Entries>` + 短互斥）、`hasObservers()` relaxed 读、回调锁外执行、异常吞掉；`MemoryEventEmitDepth`/`EventEmitScope` 防同线程嵌套广播 |
| `MemoryStatisticsObserver` | 轻量统计 | 64 线程桶原子计数 + 16 分片尺寸表（CurrentBytes/PeakBytes 配对口径） |
| `MemoryLeakDetectorObserver` | 泄漏检测 | 存活分配 map + `getLeakSnapshot/reportLeaks` |
| `MemoryTracker` | 全局跟踪器（16 分片，按指针哈希） | 每分片 `ActiveAllocations / FreedAllocations / FreedOrder / Timeline / Issues / Statistics`；时间线/问题/存活记录聚合出 `MemoryTrackerReport`；JSON 报告（含 `MetadataBudget` 章节）；hook 事件（`onHookAllocation/Free/Reallocate`）与引擎事件同库；自身容器走 `MetadataAllocator` + 抑制计数防自递归 |
| `MemoryBench` | 内部计时点位 | `EMemoryBenchPoint`（EngineAllocate/ThreadCacheAllocate/CentralPoolFetchBatch/PageAllocatorAcquireSpan/…）；`INFRA_MEM_BENCH_SCOPE` 默认空操作 |
| `SpinLock` | 自旋锁 | Linux glibc 用 `pthread_spinlock`；其余 TTAS + 指数退避 + yield；`alignas(64)` |
| `prefetchRead/prefetchWrite` / `relax` | 预取 / 让出原语 | 热路径提示 |

---

## 4. 结构-关系总表

| 结构 | 层 | 持有者/被谁使用 | 上游（用什么） | 下游（被谁用） |
|---|---|---|---|---|
| `BootstrapArena` | L0 | 全局单例 | `VirtualMemory` | MetadataBudget(AccountingOnly)、ScratchSlab 对象 |
| `MetadataBudget` | L0.5 | 全局单例 | BootstrapArena / VirtualMemory | 所有元数据分配点（见 §3.2） |
| `VirtualMemory` | L1 | 静态 | OS | PageAllocator、MetadataBudget(Enforced)、引擎 dedicated 路径 |
| `VirtualRegion` | L1 | 按值传递 | `VirtualMemory` | RegionCursor、DedicatedAllocation |
| `PageSpan` | L1 | 按值传递 | PageAllocator | MemSpan、ScratchSlab |
| `PageAllocator` | L2 | MemoryAllocatorEngine | VirtualMemory、MetadataBudget、RadixTreeMap | CentralPool、AllocatorFacade::acquirePages、ScratchAllocator |
| `RegionCursor` / `Shard` | L2 | PageAllocator | VirtualRegion、MetadataBudget | acquireSpan/releaseSpan 内部状态 |
| `RadixTreeMap` | L2 | Shard.RegionIndex | MetadataBudget | RegionId→RegionCursor 反查 |
| `CentralPool` | L3 | MemoryAllocatorEngine | PageAllocator、PageToSpanTable、MemSpan 池 | ThreadCache、probeBlock(释放路径) |
| `MemSpan` | L3 | CentralPool 对象池 | PageSpan | ThreadCache/CentralPool 块流转 |
| `FreeList` | L3/L4 | ThreadCache、MemSpan | 复用块首 8 字节 | 空闲块链 |
| `PageToSpanTable` | L3 | CentralPool | MetadataBudget(acquireChunk) | `probeBlock` 指针反查 |
| `ThreadCache` | L4 | ThreadCacheRegistry(TLS) | CentralPool、MetadataBudget | Engine 快路径 |
| `MemoryAllocatorEngine` | L5 | 单例 | 上述全部 + EventBus | AllocatorFacade |
| `AllocatorFacade` | L6 | 静态 | MemoryAllocatorEngine | 全局 new 替换、STL/PMR 适配器、ScratchAllocator 溢出、外部用户 |
| `ScratchAllocator` | L6 旁路 | 静态 + TLS | PageAllocator(slab)、AllocatorFacade(溢出) | GPU staging / 临时容器 |
| `MemoryEventBus` | 横切 | MemoryAllocatorEngine | — | 三个观察器 / MemoryTracker |
| `MemoryTracker` | 横切 | 全局单例 | MemoryEventBus、MetadataBudget | 报告/遥测 |

---

## 5. 数据流

### 5.1 小对象分配（release 快路径）

```
AllocatorFacade::allocate
 → MemoryAllocatorEngine::allocateWithLifetime<Default>
    [turbo 直通] sizeToClassIndex(size)
 → ThreadCacheRegistry::self() → ThreadCache::allocate(class)
    命中 → FreeLists[class].pop()  ──────────────→ 返回
    未命中 → refillFromDeferred → drainDeferredToCentral
 → CentralPool::fetchBatch(class)
    · Partial/Empty span 取块（stealBlocks 跨 shard 偷块）
    · 无 span → createSpanForClass
 → createSpanForClass:
    PageAllocator::acquireSpan(pages)
      → 空闲 span 拆分 / RegionCursor 页级 bump / 新 region(reserve+commit)
    → MemSpan::setup（按 BlockSize 建侵入式空闲链）
    → PageToSpanTable::registerPage（页 → span）
    → pushBatch 进 ThreadCache FreeList
```

### 5.2 小对象释放

```
AllocatorFacade::deallocate
 → deallocateWithLifetime
    [turbo] CentralPool::probeBlock(ptr) → PageToSpanTable::lookup（2 次 acquire load）
 → ThreadCache::deallocate(class, blockSize, rawPtr)
    FreeLists[class].push()；超预算 → spillToDeferred → drainDeferredToCentral
 → CentralPool::returnBatch → applyReturnedBatchLocked（块回 span，更新 Partial/Empty）
    · trim 空 span → releaseDeferredSpans
 → PageAllocator::releaseSpan → VirtualMemory::decommit（采样）
```

### 5.3 大对象 / 高对齐（dedicated）

```
allocate：非 small → acquireDedicatedRegion(region 缓存命中/未命中)
        → VirtualMemory::reserveAndCommit
        → DedicatedAllocationShard.emplace（DedicatedMapAllocator 节点池）
release：probeBlock 未命中 → releaseDedicatedBlock → dedicated 表按指针反查
        → releaseDedicatedRegion（回 region 缓存或 release）
```

### 5.4 页级直供

```
AllocatorFacade::acquirePages / releasePages
  → MemoryAllocatorEngine::acquirePages / releasePages
  → PageAllocator::acquireSpan / releaseSpan
```

### 5.5 Scratch 帧内存

```
ScratchAllocator::allocate
 ├─ ≤ MaxBumpAllocation 且 ≤ 页对齐 ─→ 当前 slab bump（放不下 → growSlab）
 │                                      growSlab → AllocatorFacade::acquirePages（复用空闲池保留 backing 或新取页）
 └─ 大块/超对齐 ─→ allocateTransient(total, ..., ScratchResourceId) + 头插溢出链
mark()  → 记录 {SlabsTail, Bump, OverflowHead, FrameId, Active}
release(m) → 回卷 bump、归还后缀 slab 到空闲池、释放后缀溢出块
reset() → 回收非活跃缓冲（slab 超预算 releasePages 成空壳 + 溢出逐块 deallocateTransient）
```

### 5.6 事件 / 观测

```
emitAllocationEvent / emitDeallocationEvent
 → MemoryEventBus::emit（重入防护 + 快照复制）
   → MemoryStatisticsObserver.onMemoryEvent
   → MemoryLeakDetectorObserver.onMemoryEvent
   → MemoryTracker.onMemoryEvent（16 分片聚合）
VM 慢路径事件(Reserve/Commit/Decommit/Release) 经有界队列在帧边界投递(setCurrentFrame 排空)
```

---

## 6. 关键设计决策

| 决策 | 说明 |
|---|---|
| 元数据与游戏堆隔离 | 全部内部元数据经 `MetadataBudget`/`BootstrapArena`，全局 new 替换后无自递归 |
| 释放不信任调用方尺寸 | 统一经 `probeBlock` 页表反查真实 class；错尺寸/错对齐不泄漏不污染 |
| turbo 直通快路径 | Release + 无观察者 + 常规小对象时完全绕过管线，与 malloc lookaside 同量级 |
| 帧边界不清空线程缓存 | `setCurrentFrame` 只打帧号 + 排空 VM 事件；工作集热度跨帧保持 |
| 页分配三路径 + 锁外 syscall | 元数据决策在锁内、commit/decommit 在锁外；大 span 采样 decommit 减少 churn |
| 页表无锁反查 + 共享索引锁 | 查找 2 次 acquire load；span 生命周期由 `SpanIndexMutex` 保护 |
| Scratch 双缓冲 + 解耦 | 回收时机由驱动（fence）决定；缓冲数 ≥ maxFramesInFlight+1 时才安全 |
| P4 可回缩元数据 | span 池 chunk / 空 region / dedicated 节点经 `releaseChunk` 整块归还系统 |

---

## 7. 编译开关（[CMakeLists.txt](CMakeLists.txt)）

| 开关 | 默认 | 作用 |
|---|---|---|
| `PICTOR_MEM_OVERRIDE_GLOBAL_NEW` | ON | 编译 `StandardNewDelete.cpp`，全局 new/delete 覆盖 |
| `PICTOR_MEM_DEBUG_GUARDS` | OFF | 每分配守卫头 + 前后守卫 + poison |
| `PICTOR_MEM_UAF_DETECTION` | OFF | quarantine 延迟释放 + UAF 扫描（联动开启 guards） |
| `PICTOR_MEM_INTERNAL_BENCH_TIMING` | OFF | 分配器内部计时/计数 |
| `PICTOR_MEM_CAPTURE_STACK` | OFF | 分配栈哈希 |
| `PICTOR_MEM_DEBUG_INSTRUMENT_DEBUG_BUILDS` | ON | Debug 配置自动开启 guards+UAF |
| `PICTOR_MEM_METADATA_TEST_HOOKS` | OFF | MetadataBudget OOM 注入测试钩子 |
| `PICTOR_MEM_GUARD_PAGES` | OFF | 页级 guard page（H2）：守卫分配两侧各一页 PROT_NONE，越界瞬间 SIGSEGV |
| `PICTOR_MEM_RANDOM_CANARY` | OFF | 随机盐 canary（H2，联动开启 guards）：守卫/投毒字节按每进程盐+AllocationId 派生 |
| `PICTOR_MEM_POINTER_ENCODING` | OFF | 空闲块 next 指针混淆（H2）：freelist 元数据编码，写坏即非法地址 |

`MemoryCommon.hpp` 内的编译期宏（`INFRA_MEM_ENABLE_LAZY_COMMIT` 等）按上述开关经 PUBLIC 定义传播，保证库与测试 ODR 一致。

---

## 8. 契约与注意事项

- **通用堆**：准确契约是"多线程 + TLS 快路径 + 分片慢路径"，不是无锁/有界延迟；音频回调、渲染提交等不可阻塞路径应使用预留容量。
- **观察者**：必须在任何分配发生前绑定，实例在解绑前保持存活；回调内解绑需在回调外再解绑一次。
- **configure**：首次使用前调用，晚配置返回 false。
- **线程退出**：工作线程关闭时调用 `onThreadExit`（含 TLS 缓存回收与 quarantine 排空）。
- **ScratchAllocator**：线程亲和；无逐块 free；指针有效到下一次 `reset()/release(mark)`；不调用析构函数；mark/release 严格 LIFO 且同帧同缓冲配对；`reset()` 前须确认 fence 完成。
- **页面/大页**：共享页区只用系统页；显式大页仅用于独占整块映射。

---

## 9. 测试

位于 `tests/memory/`：`MemoryAllocatorTests`（门面/守卫/自举）、`MemoryContractTests`（接口契约/事件总线/观测）、`SpanLifetimeTests`（span 并发回归，TSan）、`CacheCountTests`（缓存边界，ASan/UBSan）、`MetadataBudgetTests`（元数据预算 OOM 注入）、`ScratchAllocatorTests`（帧分配器 bump/嵌套 mark/溢出/双缓冲）。
