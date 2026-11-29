//
// MemoryAllocEngine.cpp — MemoryAllocatorEngine 非模板实现.
//
// 全部非模板成员函数集中在本文件: 构造/销毁、单例生命周期、请求校验与布局、
// dedicated 区域管理、quarantine 排水、事件广播、统计聚合与内部系统封装。
// 模板路径(allocateWithLifetime / allocateRawBlock 等)保留在头文件以便内联。
//

#include <infra/memory/detail/MemoryAllocEngine.hpp>

#include <memory>
#include <new>

namespace infra::mem{

MemoryAllocatorEngine::MemoryAllocatorEngine(const AllocatorConfig &InConfig)
    : Config(InConfig),
      PageAllocator(Config),
      CentralPool(PageAllocator),
      ActiveDedicatedShardCount(determineShardCount(MaxDedicatedShardCount)),
      ActiveQuarantineShardCount(determineShardCount(MaxQuarantineShardCount)) {
    ThreadCacheRegistry::bind(CentralPool, Config);
    // OS 层慢路径事件(Reserve/Commit/Decommit/Release)接入总线
    VirtualMemory::bindEventBus(&EventBus);
}

MemoryAllocatorEngine::~MemoryAllocatorEngine() {
    releaseDedicatedNodeChunks();
}

MemoryAllocatorEngine &MemoryAllocatorEngine::Self() {
    // 构造一次性完成；SelfConstructed 只在首次构造时置位，避免在每次
    // allocate/deallocate 热路径上对共享原子做 release 写造成缓存行失效.
    static MemoryAllocatorEngine* engine = []() {
        auto* Instance = new MemoryAllocatorEngine(getGlobalConfig());
        SelfConstructed().store(true, std::memory_order_release);
        return Instance;
    }();
    return *engine;
}

void MemoryAllocatorEngine::configureBeforeFirstUse(const AllocatorConfig &InConfig) {
    if (SelfConstructed().load(std::memory_order_acquire)) {
        return;
    }

    getGlobalConfig() = InConfig;
}

void *MemoryAllocatorEngine::allocate(const AllocationDescriptor &Descriptor) {
    return allocateWithLifetime<AllocationLifetime::Default>(Descriptor);
}

void MemoryAllocatorEngine::deallocate(void* Ptr, const AllocationDescriptor &Descriptor) noexcept {
    deallocateWithLifetime<AllocationLifetime::Default>(Ptr, Descriptor);
}

void MemoryAllocatorEngine::applyProbeToLayout(AllocationContext &Context, const CentralPool::BlockProbe &Probe) noexcept {
    Context.Layout.SizeClassIndex = Probe.SizeClassIndex;
    Context.Layout.BlockSize      = Probe.BlockSize;
    Context.Runtime.RawPtr        = Probe.RawPtr;
    Context.Layout.UserOffset     = Probe.UserOffset;
}

MemoryEventBus &MemoryAllocatorEngine::getEventBus() noexcept {
    return EventBus;
}

std::uint32_t MemoryAllocatorEngine::getCurrentFrame() const noexcept {
    return CurrentFrame.load(std::memory_order_relaxed);
}

void MemoryAllocatorEngine::setCurrentFrame(const std::uint32_t Frame) noexcept {
    CurrentFrame.store(Frame, std::memory_order_relaxed);
    ThreadCacheRegistry::onThreadIdle();
}

void MemoryAllocatorEngine::onThreadExit() noexcept {
    flushQuarantine();
    ThreadCacheRegistry::onThreadExit();
    if constexpr (MemoryCompileEnableInternalBenchTiming) {
        memoryBenchPrintSummary();
    }
}

size_t MemoryAllocatorEngine::prewarm(const std::vector<MemoryPrewarmRequest> &Requests) {
    size_t warmed = 0;

    for (const MemoryPrewarmRequest &Request: Requests) {
        if (Request.Size == 0 || Request.Count == 0) {
            continue;
        }

        AllocationDescriptor Descriptor;
        Descriptor.Size         = Request.Size;
        Descriptor.Alignment    = Request.Alignment;
        Descriptor.ResourceId   = Request.ResourceId;
        Descriptor.IsZeroMemory = Request.ZeroInitialize;

        std::vector<void *> blocks;
        blocks.reserve(Request.Count);

        for (std::uint32_t I = 0; I < Request.Count; ++I) {
            void* Ptr = nullptr;
            switch (Request.Lifetime) {
                case AllocationLifetime::Persistent:
                    Ptr = allocateWithLifetime<AllocationLifetime::Persistent>(Descriptor);
                    break;
                case AllocationLifetime::Transient:
                    Ptr = allocateWithLifetime<AllocationLifetime::Transient>(Descriptor);
                    break;
                default:
                    Ptr = allocateWithLifetime<AllocationLifetime::Default>(Descriptor);
                    break;
            }

            if (!Ptr) {
                break;
            }

            blocks.push_back(Ptr);
            ++warmed;
        }

        for (void* Ptr: blocks) {
            switch (Request.Lifetime) {
                case AllocationLifetime::Persistent:
                    deallocateWithLifetime<AllocationLifetime::Persistent>(Ptr, Descriptor);
                    break;
                case AllocationLifetime::Transient:
                    deallocateWithLifetime<AllocationLifetime::Transient>(Ptr, Descriptor);
                    break;
                default:
                    deallocateWithLifetime<AllocationLifetime::Default>(Ptr, Descriptor);
                    break;
            }
        }
    }

    flushQuarantine();
    return warmed;
}

void MemoryAllocatorEngine::flushDeferredFrees() noexcept {
    flushQuarantine();
    ThreadCacheRegistry::onThreadIdle();
}

MemoryAllocatorEngine::RuntimeStats MemoryAllocatorEngine::getRuntimeStats() noexcept {
    AllocatorRuntimeStatsSnapshot Stats;
    const auto                    pageToSpanStats = CentralPool.getPageToSpanPoolStats();
    Stats.PageToSpanEntryCount                    = pageToSpanStats.EntryCount;
    Stats.SpanObjectPoolAllocated                 = pageToSpanStats.SpanObjectsAllocated;
    Stats.SpanObjectPoolInUse                     = pageToSpanStats.SpanObjectsInUse;
    Stats.SpanObjectPoolUsageRatio                = pageToSpanStats.SpanObjectPoolUsageRatio;

    const auto regionIndexStats                 = PageAllocator.getRegionIndexPoolStats();
    Stats.RegionIndexRegionCount                = regionIndexStats.RegionCount;
    Stats.RegionIndexEntryCount                 = regionIndexStats.EntryCount;
    Stats.RegionIndexLevel1NodesUsed            = regionIndexStats.Level1NodesUsed;
    Stats.RegionIndexLevel1NodesCapacity        = regionIndexStats.Level1NodesCapacity;
    Stats.RegionIndexLevel1UsageRatio           = regionIndexStats.Level1UsageRatio;
    Stats.RegionIndexLevel2NodesUsed            = regionIndexStats.Level2NodesUsed;
    Stats.RegionIndexLevel2NodesCapacity        = regionIndexStats.Level2NodesCapacity;
    Stats.RegionIndexLevel2UsageRatio           = regionIndexStats.Level2UsageRatio;
    Stats.RegionIndexPoolExhaustionWarningCount = regionIndexStats.PoolExhaustionWarningCount;

    {
        for (size_t I = 0; I < ActiveDedicatedShardCount; ++I) {
            DedicatedAllocationShard &Shard = DedicatedAllocationShards[I];
            std::lock_guard<SpinLock> Lock(Shard.Mutex);
            Stats.DedicatedAllocationCount += Shard.Allocations.size();
        }
    }

    {
        for (size_t I = 0; I < DedicatedCacheBucketCount; ++I) {
            DedicatedRegionCacheBucket &Bucket = DedicatedRegionCache[I];
            std::lock_guard<SpinLock>   Lock(Bucket.Mutex);
            if (Bucket.SizeKey != 0 && Bucket.Count > 0) {
                ++Stats.DedicatedCacheBucketCount;
            }
        }
        Stats.DedicatedCacheBytes = DedicatedCacheBytes.load(std::memory_order_relaxed);
    }

    {
        for (size_t I = 0; I < ActiveQuarantineShardCount; ++I) {
            QuarantineShard &Shard     = QuarantineShards[I];
            Stats.QuarantineEntryCount += Shard.Entries.getSize();
            Stats.QuarantineBytes      += Shard.Bytes.load(std::memory_order_relaxed);
        }
    }

    return Stats;
}

// ---- 内部系统外部封装 ----------------------------------------------------------

size_t MemoryAllocatorEngine::getPageSize() const noexcept {
    return PageAllocator.getPageSize();
}

PageSpan MemoryAllocatorEngine::acquirePages(const size_t PageCount) {
    return PageAllocator.acquireSpan(PageCount);
}

void MemoryAllocatorEngine::releasePages(const PageSpan &Span) noexcept {
    PageAllocator.releaseSpan(Span);
}

CentralPool::PageToSpanPoolStats MemoryAllocatorEngine::getCentralPoolStats() {
    return CentralPool.getPageToSpanPoolStats();
}

size_t MemoryAllocatorEngine::getCurrentThreadCacheBytes() noexcept {
    if (ThreadCache* Cache = ThreadCacheRegistry::tryGet()) {
        return Cache->getCurrentBytes();
    }
    return 0;
}

size_t MemoryAllocatorEngine::getCurrentThreadCacheDeferredBytes() noexcept {
    if (ThreadCache* Cache = ThreadCacheRegistry::tryGet()) {
        return Cache->getDeferredBytes();
    }
    return 0;
}

// ---- 静态辅助 ------------------------------------------------------------------

AllocatorConfig &MemoryAllocatorEngine::getGlobalConfig() {
    static AllocatorConfig Config;
    return Config;
}

std::atomic<bool> &MemoryAllocatorEngine::SelfConstructed() {
    static std::atomic<bool> Value = false;
    return Value;
}

void *MemoryAllocatorEngine::getZeroSizeAllocationPointer() noexcept {
    alignas(std::max_align_t) static std::byte Sentinel = std::byte{0};
    return &Sentinel;
}

bool MemoryAllocatorEngine::isZeroSizeAllocationPointer(const void* Ptr) noexcept {
    return Ptr == getZeroSizeAllocationPointer();
}

// ---- 管线阶段 ------------------------------------------------------------------

void MemoryAllocatorEngine::prepareContext(AllocationContext &Context, const bool FillObserverMetadata) {
    Context.Stage               = AllocationStage::Prepare;
    Context.Metadata.ResourceId = Context.Descriptor.ResourceId;
    Context.Metadata.FrameIndex = Context.Descriptor.FrameIndex != 0
                                      ? Context.Descriptor.FrameIndex
                                      : CurrentFrame.load(std::memory_order_relaxed);

    // AllocationId 仅在观测器或 Debug 守卫需要时才生成；Release 无观测器时
    // 跳过，省去 thread_local 访问(macOS 上 TLV 查找有可观的固定开销).
    if (FillObserverMetadata || MemoryCompileEnableDebugGuards) {
        Context.Metadata.AllocationId = generateAllocationId();
    }
    else {
        Context.Metadata.AllocationId = 0;
    }

    if (!FillObserverMetadata) {
        Context.Metadata.ThreadId  = {};
        Context.Metadata.Timestamp = 0;
        Context.Metadata.StackId   = 0;
        return;
    }

    Context.Metadata.ThreadId = std::this_thread::get_id();
    if constexpr (MemoryCompileEnableDebugGuards) {
        Context.Metadata.Timestamp = getTimestampNs();
    }
    else {
        Context.Metadata.Timestamp = 0;
    }
    Context.Metadata.StackId = captureStackId();
}

bool MemoryAllocatorEngine::validateRequest(AllocationContext &Context) {
    Context.Stage = AllocationStage::Validate;

    if (Context.Descriptor.Size == 0) {
        Context.Result.ErrorCode = std::make_error_code(std::errc::invalid_argument);
        return false;
    }

    if (!isPowerOfTwo(Context.Descriptor.Alignment)) {
        Context.Result.ErrorCode = std::make_error_code(std::errc::invalid_argument);
        return false;
    }

    if (Context.Descriptor.Alignment < alignof(void *)) {
        Context.Descriptor.Alignment = alignof(void *);
    }

    return true;
}

bool MemoryAllocatorEngine::buildLayout(AllocationContext &Context) {
    Context.Stage                     = AllocationStage::Layout;
    Context.Layout                    = {};
    Context.Layout.RequestedSize      = Context.Descriptor.Size;
    Context.Layout.RequestedAlignment = Context.Descriptor.Alignment;

    if constexpr (MemoryCompileEnableDebugGuards) {
        Context.Layout.HeaderSize = sizeof(DebugHeader);
        Context.Layout.FrontGuard = 16;
        Context.Layout.BackGuard  = 16;
    }

    const size_t Prefix  = Context.Layout.HeaderSize + Context.Layout.FrontGuard;
    Context.Layout.UserOffset = alignup(Prefix, Context.Descriptor.Alignment);

    size_t Total = 0;
    if (!checkedAdd(Context.Layout.UserOffset, Context.Descriptor.Size, Total)) {
        Context.Result.ErrorCode = std::make_error_code(std::errc::value_too_large);
        return false;
    }

    if (!checkedAdd(Total, Context.Layout.BackGuard, Total)) {
        Context.Result.ErrorCode = std::make_error_code(std::errc::value_too_large);
        return false;
    }

    Context.Layout.TotalSize = Total;

    const bool IsSmallAlignment = Context.Descriptor.Alignment <= SmallBlockAlignment;
    if (IsSmallAlignment) {
        const std::uint16_t ClassIndex = sizeToClassIndex(Total);
        if (ClassIndex != InvalidSizeClass) {
            Context.Layout.SizeClassIndex    = ClassIndex;
            Context.Layout.BlockSize         = classIndexToSize(ClassIndex);
            Context.Layout.TotalSize         = Context.Layout.BlockSize;
            Context.Layout.IsSmallAllocation = true;
            return true;
        }
    }

    Context.Layout.IsSmallAllocation = false;
    const size_t pageSize       = PageAllocator.getPageSize();
    size_t       ReserveBytes   = 0;
    if (!checkedAdd(Context.Layout.TotalSize, Context.Descriptor.Alignment, ReserveBytes)) {
        Context.Result.ErrorCode = std::make_error_code(std::errc::value_too_large);
        return false;
    }

    Context.Layout.TotalSize = alignup(ReserveBytes, pageSize);
    return true;
}

void MemoryAllocatorEngine::initializeLayout(AllocationContext &Context) {
    Context.Stage = AllocationStage::Initialize;

    if (Context.Descriptor.IsZeroMemory) {
        std::memset(Context.Runtime.UserPtr, 0, Context.Descriptor.Size);
    }

    if constexpr (MemoryCompileEnableDebugGuards) {
        if (!Context.Descriptor.IsZeroMemory) {
            std::memset(Context.Runtime.UserPtr, AllocatedPattern, Context.Descriptor.Size);
        }

        auto* Header               = reinterpret_cast<DebugHeader *>(Context.Runtime.RawPtr);
        Header->Magic              = DebugHeaderMagic;
        Header->Version            = 1;
        Header->AllocationId       = Context.Metadata.AllocationId;
        Header->RequestedSize      = Context.Descriptor.Size;
        Header->RequestedAlignment = static_cast<std::uint32_t>(Context.Descriptor.Alignment);
        Header->SizeClassIndex     = Context.Layout.SizeClassIndex;
        Header->FrontGuardBytes    = static_cast<std::uint32_t>(Context.Layout.FrontGuard);
        Header->BackGuardBytes     = static_cast<std::uint32_t>(Context.Layout.BackGuard);

        if (Context.Layout.FrontGuard > 0) {
            std::memset(
                        Context.Runtime.RawPtr + Context.Layout.HeaderSize,
                        FrontGuardPattern,
                        Context.Layout.FrontGuard);
        }

        if (Context.Layout.BackGuard > 0) {
            std::memset(
                        Context.Runtime.UserPtr + Context.Descriptor.Size,
                        BackGuardPattern,
                        Context.Layout.BackGuard);
        }
    }
}

void MemoryAllocatorEngine::destroyLayout(AllocationContext &Context) noexcept {
    Context.Stage = AllocationStage::Destroy;

    if constexpr (MemoryCompileEnableDebugGuards) {
        auto*      Header     = reinterpret_cast<DebugHeader *>(Context.Runtime.RawPtr);
        const bool MagicOk    = Header->Magic == DebugHeaderMagic;
        const bool IsHeaderOk = MagicOk && Header->RequestedSize == Context.Descriptor.Size;

        bool IsGuardsOk = true;
        if (IsHeaderOk) {
            const std::byte* front_guard = Context.Runtime.RawPtr + Context.Layout.HeaderSize;
            for (size_t I = 0; I < Context.Layout.FrontGuard; ++I) {
                if (static_cast<std::uint8_t>(front_guard[I]) != FrontGuardPattern) {
                    IsGuardsOk = false;
                    break;
                }
            }

            if (IsGuardsOk) {
                const std::byte* BackGuard = Context.Runtime.UserPtr + Context.Descriptor.Size;
                for (size_t I = 0; I < Context.Layout.BackGuard; ++I) {
                    if (static_cast<std::uint8_t>(BackGuard[I]) != BackGuardPattern) {
                        IsGuardsOk = false;
                        break;
                    }
                }
            }
        }

        if (!IsHeaderOk || !IsGuardsOk) {
            emitGuardCorruption(Context);
        }

        Header->Magic = 0;

        // 使用 header 中记录的真实分配大小做 poison：即使调用方传入错误的 size，
        // 也不会越界写坏相邻 block 的 freelist 头指针.
        const size_t PoisonBytes = MagicOk ? Header->RequestedSize : 0;
        if (PoisonBytes > 0) {
            std::memset(Context.Runtime.UserPtr, FreedPattern, PoisonBytes);
        }
    }
}

// ---- dedicated 大对象 ----------------------------------------------------------

bool MemoryAllocatorEngine::releaseDedicatedBlock(AllocationContext &Context) noexcept {
    DedicatedAllocation Record;
    {
        auto &[Mutex, Allocations] = getDedicatedAllocationShard(Context.Runtime.UserPtr);

        std::lock_guard Lock(Mutex);

        const uint64_t Key = dedicatedAllocationKey(Context.Runtime.UserPtr);
        const auto     It  = Allocations.find(Key);
        if (It == Allocations.end()) {
            return false;
        }

        DedicatedAllocationNode* Node = It->second;
        Record                        = Node->Record;
        Allocations.erase(It);
        releaseDedicatedAllocationNode(Node);
    }

    Context.Layout.UserOffset    = Record.UserOffset;
    Context.Layout.TotalSize     = Record.Region.ReservedSize;
    Context.Descriptor.Size      = Record.RequestedSize;
    Context.Descriptor.Alignment = Record.RequestedAlignment;
    Context.Runtime.RawPtr       = Record.Region.Base;
    Context.Runtime.IsFromOS     = true;

    destroyLayout(Context);

    VirtualRegion Region = Record.Region;
    releaseDedicatedRegion(Region, Record.Lifetime);
    return true;
}

void MemoryAllocatorEngine::releaseDedicatedRegion(VirtualRegion &Region, const AllocationLifetime Lifetime) noexcept {
    if (!Region.isValid()) {
        return;
    }

    if (Config.EnableDedicatedRegionCache && Lifetime == AllocationLifetime::Transient) {
        const size_t     NormalizedSize = normalizeDedicatedCacheSize(Region.ReservedSize);
        constexpr size_t MaxProbe       = MemoryFacadeDedicatedCacheMaxProbe;
        for (size_t Probe = 0; Probe < MaxProbe; ++Probe) {
            DedicatedRegionCacheBucket &Bucket = DedicatedRegionCache[
                (dedicatedRegionCacheBucketIndex(Region.ReservedSize) + Probe) % DedicatedCacheBucketCount];
            std::lock_guard<SpinLock> Lock(Bucket.Mutex);

            if (Bucket.Count == 0 && Bucket.SizeKey != 0 && Bucket.SizeKey != NormalizedSize) {
                Bucket.SizeKey = NormalizedSize;
            }

            if (Bucket.SizeKey != 0 && Bucket.SizeKey != NormalizedSize) {
                continue;
            }

            if (Bucket.SizeKey == 0) {
                Bucket.SizeKey = NormalizedSize;
            }

            const size_t BucketLimit = std::min<size_t>(
                                                                  DedicatedCacheBucketCapacity,
                                                                  Config.DedicatedRegionCacheMaxEntriesPerSize);
            if (Bucket.Count >= BucketLimit) {
                break;
            }

            const size_t CurrentCachedBytes = DedicatedCacheBytes.load(std::memory_order_relaxed);
            if (CurrentCachedBytes + Region.ReservedSize > Config.DedicatedRegionCacheLimitBytes) {
                break;
            }

            INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::DedicatedCacheRecycle);

            VirtualMemory::decommit(Region, 0, Region.ReservedSize);
            Bucket.Regions[Bucket.Count++] = Region;
            DedicatedCacheBytes.fetch_add(Region.ReservedSize, std::memory_order_relaxed);
            Region = {};
            return;
        }
    }

    VirtualMemory::release(Region);
}

// ---- quarantine ----------------------------------------------------------------

bool MemoryAllocatorEngine::shouldQuarantineSmallBlock(const AllocationContext &Context) const noexcept {
    if constexpr (MemoryCompileEnableUseAfterFreeDetection && MemoryCompileEnableDebugGuards) {
        return Context.Layout.IsSmallAllocation && Context.Runtime.RawPtr != nullptr;
    }
    else {
        return false;
    }
}

void MemoryAllocatorEngine::drainQuarantineShard(QuarantineShard &Shard, const bool ForceAll) {
    INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::QuarantineDrain);

    const size_t ByteLimit  = quarantineByteLimitPerShard();
    const size_t EntryLimit = quarantineEntryLimitPerShard();

    for (;;) {
        if (!ForceAll) {
            const size_t Bytes     = Shard.Bytes.load(std::memory_order_relaxed);
            const bool   overBytes = Bytes > ByteLimit;

            if (const bool overEntries = Shard.Entries.getSize() > EntryLimit; !overBytes && !overEntries) {
                break;
            }
        }

        const auto Popped = Shard.Entries.tryPop();
        if (!Popped) {
            break;
        }

        const SmallBlockQuarantineEntry Entry = *Popped;
        Shard.Bytes.fetch_sub(Entry.BlockSize, std::memory_order_relaxed);
        releaseSingleQuarantineEntry(Entry);
    }
}

void MemoryAllocatorEngine::releaseSingleQuarantineEntry(const SmallBlockQuarantineEntry &Entry) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::QuarantineReleaseEntry, Entry.SizeClassIndex);

    if (!isQuarantinePatternIntact(Entry)) {
        emitUseAfterFree(Entry);
    }

    switch (Entry.Lifetime) {
        case AllocationLifetime::Persistent:
            releaseSmallBlock<AllocationLifetime::Persistent>(
                                                              Entry.SizeClassIndex,
                                                              Entry.BlockSize,
                                                              Entry.RawPtr);
            break;
        case AllocationLifetime::Transient:
            releaseSmallBlock<AllocationLifetime::Transient>(
                                                             Entry.SizeClassIndex,
                                                             Entry.BlockSize,
                                                             Entry.RawPtr);
            break;
        default:
            releaseSmallBlock<AllocationLifetime::Default>(
                                                           Entry.SizeClassIndex,
                                                           Entry.BlockSize,
                                                           Entry.RawPtr);
            break;
    }
}

bool MemoryAllocatorEngine::isQuarantinePatternIntact(const SmallBlockQuarantineEntry &Entry) const noexcept {
    const std::uint8_t* Bytes = reinterpret_cast<const std::uint8_t *>(Entry.RawPtr + Entry.UserOffset);
    for (size_t I = 0; I < Entry.UserSize; ++I) {
        if (Bytes[I] != FreedPattern) {
            return false;
        }
    }

    return true;
}

void MemoryAllocatorEngine::flushQuarantine() noexcept {
    for (size_t I = 0; I < ActiveQuarantineShardCount; ++I) {
        QuarantineShard &Shard = QuarantineShards[I];
        drainQuarantineShard(Shard, true);
    }
}

// ---- 事件广播 ------------------------------------------------------------------

void MemoryAllocatorEngine::emitAllocationEvent(AllocationContext &Context) {
    Context.Stage = AllocationStage::Notify;
    if (!EventBus.hasObservers()) {
        return;
    }

    MemoryEvent Event;
    Event.Type            = MemoryEventType::Allocate;
    Event.UserPtr         = Context.Runtime.UserPtr;
    Event.Size            = Context.Descriptor.Size;
    Event.Alignment       = Context.Descriptor.Alignment;
    Event.AllocationId    = Context.Metadata.AllocationId;
    Event.Timestamp       = Context.Metadata.Timestamp;
    Event.ThreadId        = Context.Metadata.ThreadId;
    Event.FrameIndex      = Context.Metadata.FrameIndex;
    Event.ResourceId      = Context.Metadata.ResourceId;
    Event.FromThreadCache = Context.Runtime.IsFromThreadCache;
    Event.FromCentralPool = Context.Runtime.IsFromCentralPool;
    Event.FromOS          = Context.Runtime.IsFromOS;
    Event.Context         = &Context;
    EventBus.emit(Event);

    if (Context.Runtime.IsFromThreadCache) {
        Event.Type = MemoryEventType::ThreadCacheHit;
        EventBus.emit(Event);
    }
    else {
        Event.Type = MemoryEventType::ThreadCacheMiss;
        EventBus.emit(Event);
    }

    if (Context.Runtime.IsFromCentralPool) {
        Event.Type = MemoryEventType::CentralFetch;
        EventBus.emit(Event);
    }
}

void MemoryAllocatorEngine::emitDeallocationEvent(AllocationContext &Context) {
    Context.Stage = AllocationStage::Notify;
    if (!EventBus.hasObservers()) {
        return;
    }

    MemoryEvent Event;
    Event.Type            = MemoryEventType::Deallocate;
    Event.UserPtr         = Context.Runtime.UserPtr;
    Event.Size            = Context.Descriptor.Size;
    Event.Alignment       = Context.Descriptor.Alignment;
    Event.AllocationId    = Context.Metadata.AllocationId;
    Event.Timestamp       = Context.Metadata.Timestamp;
    Event.ThreadId        = Context.Metadata.ThreadId;
    Event.FrameIndex      = Context.Metadata.FrameIndex;
    Event.ResourceId      = Context.Metadata.ResourceId;
    Event.FromThreadCache = Context.Runtime.IsFromThreadCache;
    Event.FromCentralPool = Context.Runtime.IsFromCentralPool;
    Event.FromOS          = Context.Runtime.IsFromOS;
    Event.Context         = &Context;
    EventBus.emit(Event);

    // CentralReturn 只在该操作确实把块还回中央池时发出
    // (Persistent 路径)；ThreadCache 的批量回流由 returnBatch 侧统计口径覆盖.
    if (Context.Runtime.IsFromCentralPool) {
        Event.Type = MemoryEventType::CentralReturn;
        EventBus.emit(Event);
    }
}

void MemoryAllocatorEngine::emitValidationFailure(AllocationContext &Context) {
    if (!EventBus.hasObservers()) {
        return;
    }

    MemoryEvent Event;
    Event.Type         = MemoryEventType::ValidationError;
    Event.UserPtr      = Context.Runtime.UserPtr;
    Event.Size         = Context.Descriptor.Size;
    Event.Alignment    = Context.Descriptor.Alignment;
    Event.AllocationId = Context.Metadata.AllocationId;
    Event.Timestamp    = Context.Metadata.Timestamp;
    Event.ThreadId     = Context.Metadata.ThreadId;
    Event.FrameIndex   = Context.Metadata.FrameIndex;
    Event.ResourceId   = Context.Metadata.ResourceId;
    Event.Context      = &Context;
    EventBus.emit(Event);
}

void MemoryAllocatorEngine::emitGuardCorruption(AllocationContext &Context) noexcept {
    if (!EventBus.hasObservers()) {
        return;
    }

    MemoryEvent Event;
    Event.Type         = MemoryEventType::GuardCorruption;
    Event.UserPtr      = Context.Runtime.UserPtr;
    Event.Size         = Context.Descriptor.Size;
    Event.Alignment    = Context.Descriptor.Alignment;
    Event.AllocationId = Context.Metadata.AllocationId;
    Event.Timestamp    = Context.Metadata.Timestamp;
    Event.ThreadId     = Context.Metadata.ThreadId;
    Event.FrameIndex   = Context.Metadata.FrameIndex;
    Event.ResourceId   = Context.Metadata.ResourceId;
    Event.Context      = &Context;
    EventBus.emit(Event);
}

void MemoryAllocatorEngine::emitUseAfterFree(const SmallBlockQuarantineEntry &Entry) noexcept {
    if (!EventBus.hasObservers()) {
        return;
    }

    MemoryEvent Event;
    Event.Type         = MemoryEventType::UseAfterFree;
    Event.UserPtr      = Entry.RawPtr + Entry.UserOffset;
    Event.Size         = Entry.UserSize;
    Event.Alignment    = 0;
    Event.AllocationId = Entry.AllocationId;
    if constexpr (MemoryCompileEnableDebugGuards) {
        Event.Timestamp = getTimestampNs();
    }
    else {
        Event.Timestamp = 0;
    }
    Event.ThreadId   = std::this_thread::get_id();
    Event.FrameIndex = Entry.FrameIndex;
    Event.ResourceId = Entry.ResourceId;
    Event.Context    = nullptr;
    EventBus.emit(Event);
}

std::uint32_t MemoryAllocatorEngine::captureStackId() const noexcept {
    if constexpr (MemoryCompileCaptureStack) {
#if defined(_WIN32)
        void*        Frames[16]{};
        const USHORT count = ::RtlCaptureStackBackTrace(2, 16, Frames, nullptr);
        uint64_t     Hash  = 1469598103934665603ull;
        for (USHORT I = 0; I < count; ++I) {
            Hash ^= static_cast<uint64_t>(reinterpret_cast<uintptr_t>(Frames[I]));
            Hash *= 1099511628211ull;
        }
        return static_cast<std::uint32_t>(Hash ^ (Hash >> 32));
#elif defined(__linux__) || defined(__APPLE__)
        void*     Frames[16]{};
        const int count = ::backtrace(Frames, 16);
        uint64_t  Hash  = 1469598103934665603ull;
        for (int I = 0; I < count; ++I) {
            Hash ^= static_cast<uint64_t>(reinterpret_cast<uintptr_t>(Frames[I]));
            Hash *= 1099511628211ull;
        }
        return static_cast<std::uint32_t>(Hash ^ (Hash >> 32));
#else
        return 0;
#endif
    }
    else {
        return 0;
    }
}

uint64_t MemoryAllocatorEngine::generateAllocationId() noexcept {
    thread_local std::uint32_t       LocalCounter = 0;
    thread_local const std::uint32_t ThreadIdHash =
        static_cast<std::uint32_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));

    const std::uint32_t Counter = LocalCounter++;
    return (static_cast<uint64_t>(ThreadIdHash) << 32) |
           static_cast<uint64_t>(Counter);
}

size_t MemoryAllocatorEngine::determineShardCount(const size_t MaxShardCount) noexcept {
    const size_t Hardware = std::thread::hardware_concurrency();
    const size_t Desired  = Hardware == 0
                                    ? MemoryFacadeMinShardCount
                                    : Hardware * MemoryFacadeShardScale;
    return std::max<size_t>(
                                 MemoryFacadeMinShardCount,
                                 std::min<size_t>(Desired, MaxShardCount));
}

uint64_t MemoryAllocatorEngine::dedicatedAllocationKey(const void* Ptr) noexcept {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(Ptr));
}

size_t MemoryAllocatorEngine::dedicatedNodePoolShardIndexForCurrentThread() noexcept {
    thread_local const size_t Hash =
        std::hash<std::thread::id>{}(std::this_thread::get_id());
    return Hash % DedicatedNodePoolShardCount;
}

MemoryAllocatorEngine::DedicatedAllocationNode *MemoryAllocatorEngine::acquireDedicatedAllocationNode() noexcept {
    DedicatedNodePoolShard &  Pool = DedicatedNodePools[dedicatedNodePoolShardIndexForCurrentThread()];
    std::lock_guard<SpinLock> Lock(Pool.Mutex);
    if (!Pool.FreeList && !growDedicatedNodePoolLocked(Pool)) {
        return nullptr;
    }

    DedicatedAllocationNode* Node = Pool.FreeList;
    Pool.FreeList                 = Node ? Node->NextFree : nullptr;
    if (Node) {
        Node->NextFree = nullptr;
    }
    return Node;
}

void MemoryAllocatorEngine::releaseDedicatedAllocationNode(DedicatedAllocationNode* Node) noexcept {
    if (!Node) {
        return;
    }

    DedicatedNodePoolShard &  Pool = DedicatedNodePools[dedicatedNodePoolShardIndexForCurrentThread()];
    std::lock_guard<SpinLock> Lock(Pool.Mutex);
    Node->Record   = {};
    Node->NextFree = Pool.FreeList;
    Pool.FreeList  = Node;
}

bool MemoryAllocatorEngine::growDedicatedNodePoolLocked(DedicatedNodePoolShard &Pool) {
    constexpr size_t                ChunkNodeCount = MemoryFacadeDedicatedNodeChunkSize;
    DedicatedAllocationNodeChunk* Chunk          =
        new(std::nothrow) DedicatedAllocationNodeChunk();
    if (!Chunk) {
        return false;
    }

    Chunk->Nodes = new(std::nothrow) DedicatedAllocationNode[ChunkNodeCount]();
    if (!Chunk->Nodes) {
        delete Chunk;
        return false;
    }

    for (size_t I = 0; I < ChunkNodeCount; ++I) {
        Chunk->Nodes[I].Record   = {};
        Chunk->Nodes[I].NextFree = Pool.FreeList;
        Pool.FreeList            = &Chunk->Nodes[I];
    }

    Chunk->Next = Pool.Chunks;
    Pool.Chunks = Chunk;
    return true;
}

void MemoryAllocatorEngine::releaseDedicatedNodeChunks() noexcept {
    for (DedicatedNodePoolShard &Pool: DedicatedNodePools) {
        std::lock_guard<SpinLock>     Lock(Pool.Mutex);
        DedicatedAllocationNodeChunk* Chunk = Pool.Chunks;
        while (Chunk) {
            DedicatedAllocationNodeChunk* Next = Chunk->Next;
            delete[] Chunk->Nodes;
            delete Chunk;
            Chunk = Next;
        }

        Pool.Chunks   = nullptr;
        Pool.FreeList = nullptr;
    }
}

size_t MemoryAllocatorEngine::normalizeDedicatedCacheSize(const size_t Size) noexcept {
    if (Size == 0) {
        return 0;
    }

    // 小尺寸直接复用中央池 size class，跨精确尺寸共享缓存桶.
    if (Size <= MaxSmallAllocation) {
        const std::uint16_t ClassIndex = sizeToClassIndex(Size);
        if (ClassIndex != InvalidSizeClass) {
            return classIndexToSize(ClassIndex);
        }
        return Size;
    }

    // 大尺寸按几何分级(2 的幂)：避免精确尺寸导致桶频繁改键抖动.
    const size_t Log2 = std::bit_width(Size - 1);
    return size_t{1} << Log2;
}

size_t MemoryAllocatorEngine::dedicatedRegionCacheBucketIndex(const size_t Size) noexcept {
    const size_t Normalized = normalizeDedicatedCacheSize(Size);
    if (Normalized <= MaxSmallAllocation) {
        const std::uint16_t ClassIndex = sizeToClassIndex(Normalized);
        return ClassIndex % DedicatedCacheBucketCount;
    }

    // 大尺寸桶区：56 个小类桶之后按 log2 映射(256KB = 2^18 起).
    constexpr size_t LargeBucketBase = 56;
    constexpr size_t MinLargeLog2    = 18;
    const size_t     Log2            = std::bit_width(Normalized) - 1;
    return std::min<size_t>(
                                 DedicatedCacheBucketCount - 1,
                                 LargeBucketBase + (Log2 - MinLargeLog2));
}

size_t MemoryAllocatorEngine::dedicatedShardIndex(const void* Ptr) const noexcept {
    if (ActiveDedicatedShardCount <= 1) {
        return 0;
    }

    const uintptr_t Address = reinterpret_cast<uintptr_t>(Ptr);
    const size_t    Mixed   = static_cast<size_t>((Address >> 4) ^ (Address >> 16));
    return Mixed % ActiveDedicatedShardCount;
}

MemoryAllocatorEngine::DedicatedAllocationShard &MemoryAllocatorEngine::getDedicatedAllocationShard(const void* Ptr) noexcept {
    return DedicatedAllocationShards[dedicatedShardIndex(Ptr)];
}

size_t MemoryAllocatorEngine::quarantineShardIndexForCurrentThread() const noexcept {
    if (ActiveQuarantineShardCount <= 1) {
        return 0;
    }

    thread_local const size_t ThreadHash =
        static_cast<size_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return ThreadHash % ActiveQuarantineShardCount;
}

MemoryAllocatorEngine::QuarantineShard &MemoryAllocatorEngine::getQuarantineShardForCurrentThread() noexcept {
    return QuarantineShards[quarantineShardIndexForCurrentThread()];
}

size_t MemoryAllocatorEngine::quarantineByteLimitPerShard() const noexcept {
    const size_t ShardCount = std::max<size_t>(1, ActiveQuarantineShardCount);
    return std::max<size_t>(1, Config.UseAfterFreeQuarantineBytes / ShardCount);
}

size_t MemoryAllocatorEngine::quarantineEntryLimitPerShard() const noexcept {
    const size_t ShardCount = std::max<size_t>(1, ActiveQuarantineShardCount);
    return std::max<size_t>(1, Config.UseAfterFreeQuarantineMaxEntries / ShardCount);
}

bool MemoryAllocatorEngine::checkedAdd(
    const size_t Left,
    const size_t Right,
    size_t &     Out) noexcept {
    if (Left > std::numeric_limits<size_t>::max() - Right) {
        Out = 0;
        return false;
    }

    Out = Left + Right;
    return true;
}

} // namespace infra::mem
