//
// MemoryAllocEngine.cpp — MemoryAllocatorEngine 非模板实现.
//
// 全部非模板成员函数集中在本文件: 构造/销毁、单例生命周期、请求校验与布局、
// dedicated 区域管理、quarantine 排水、事件广播、统计聚合与内部系统封装。
// 模板路径(allocateWithLifetime / tryAllocateRawBlock 等)保留在头文件以便内联。
//

#include <infra/memory/detail/MemoryAllocEngine.hpp>

#include <infra/memory/MemoryAllocator.hpp>

#include <memory>
#include <new>

namespace infra::mem{

#if INFRA_MEM_OVERRIDE_GLOBAL_NEW
void EnsureStandardNewDeleteLinked();
#endif

namespace {
constexpr size_t GuardBytes = 16;
constexpr size_t GuardPrefix = sizeof(DebugHeader) + GuardBytes;
constexpr size_t SmallGuardOffset = (GuardPrefix + SmallBlockAlignment - 1) & ~(SmallBlockAlignment - 1);

[[maybe_unused]] bool guardsIntact(const void *Ptr, size_t Size) noexcept {
    const auto *User = static_cast<const uint8_t *>(Ptr);
    return std::all_of(User - GuardBytes, User, [](uint8_t Byte) { return Byte == FrontGuardPattern; }) &&
           std::all_of(User + Size, User + Size + GuardBytes, [](uint8_t Byte) { return Byte == BackGuardPattern; });
}

bool fitsGuardedPayload(size_t Capacity, size_t Offset, uint64_t Size) noexcept {
    return Offset >= GuardPrefix && Offset <= Capacity && GuardBytes <= Capacity - Offset &&
           Size != 0 && Size <= Capacity - Offset - GuardBytes;
}

bool validGuardHeader(const DebugHeader &Header, size_t Capacity, size_t Offset,
                      uint16_t ClassIndex, size_t MaxAlignment) noexcept {
    return Header.Magic == DebugHeaderMagic && Header.Version == 1 &&
           Header.SizeClassIndex == ClassIndex && Header.FrontGuardBytes == GuardBytes &&
           Header.BackGuardBytes == GuardBytes && Header.RequestedAlignment >= alignof(void *) &&
           Header.RequestedAlignment <= MaxAlignment && isPowerOfTwo(Header.RequestedAlignment) &&
           fitsGuardedPayload(Capacity, Offset, Header.RequestedSize);
}

const DebugHeader *smallGuardHeader(const CentralPool::BlockProbe &Probe) noexcept {
    if (Probe.UserOffset != SmallGuardOffset || Probe.BlockSize < SmallGuardOffset) {
        return nullptr;
    }
    const auto *Header = reinterpret_cast<const DebugHeader *>(Probe.RawPtr);
    return validGuardHeader(*Header, Probe.BlockSize, Probe.UserOffset, Probe.SizeClassIndex,
                            SmallBlockAlignment) ? Header : nullptr;
}

// 配置互斥: 关闭 configureBeforeFirstUse 与首次 self() 构造之间的窄竞态窗口
// (此前 configure 直接写全局配置, 与构造线程的读取构成数据竞争).
std::mutex &getConfigMutex() noexcept {
    static std::mutex ConfigMutex;
    return ConfigMutex;
}
} // namespace

MemoryAllocatorEngine::MemoryAllocatorEngine(const AllocatorConfig &InConfig)
    : Config(InConfig),
      PageAllocator(Config),
      CentralPool(PageAllocator),
      ActiveDedicatedShardCount(determineShardCount(MaxDedicatedShardCount)),
      ActiveQuarantineShardCount(determineShardCount(MaxQuarantineShardCount)) {
    ThreadCacheRegistry::bind(CentralPool, Config);
    // 链接锚点: 保证 ThreadCache.cpp.o(含 Slot 的 TLS 定义)被拉入静态库链接.
    ThreadCacheRegistry::ensureLinked();
    // OS 层慢路径事件(Reserve/Commit/Decommit/Release)接入总线
    VirtualMemory::bindEventBus(&EventBus);
}

MemoryAllocatorEngine::~MemoryAllocatorEngine() {
    releaseDedicatedNodeChunks();
}

MemoryAllocatorEngine &MemoryAllocatorEngine::self() {
    // 自举安全: 引擎实例放置于静态存储(placement new), 不走全局 operator
    // new —— 全局 new 被本模块覆盖后, 若仍用 new 构造引擎将发生
    // "函数内静态对象初始化递归"(self → operator new → self).
    struct StorageBlock {
        alignas(MemoryAllocatorEngine) std::byte Data[sizeof(MemoryAllocatorEngine)];
    };

    static StorageBlock          Storage;
    static MemoryAllocatorEngine* engine = []() {
        // 与 configure 互斥读取配置(见 getConfigMutex 说明).
        AllocatorConfig Config;
        {
            std::lock_guard Lock(getConfigMutex());
            Config = getGlobalConfig();
            configurationClosed() = true;
        }

        // P5: 元数据预算先于引擎构造配置(span 池/页表/region cursor 等核心
        // 元数据在引擎构造期即开始分配, 需从第一笔起就受预算约束).
        MetadataBudgetConfig BudgetConfig;
        BudgetConfig.CoreBudgetBytes     = Config.MetadataCoreBudgetBytes;
        BudgetConfig.ObserverBudgetBytes = Config.MetadataObserverBudgetBytes;
        MetadataBudget::configureBeforeFirstUse(
            BudgetConfig,
            Config.MetadataBudgetEnforced
                ? EMetadataBudgetMode::Enforced
                : EMetadataBudgetMode::AccountingOnly);

        auto* Instance = new (Storage.Data) MemoryAllocatorEngine(Config);
#if INFRA_MEM_OVERRIDE_GLOBAL_NEW
        // 确保 StandardNewDelete.cpp(若编译进库)被链接: 静态库的对象文件
        // 只有被引用才会被拉入, 全局 new/delete 覆盖依赖此引用.
        EnsureStandardNewDeleteLinked();
#endif
        return Instance;
    }();
    return *engine;
}

bool MemoryAllocatorEngine::configureBeforeFirstUse(const AllocatorConfig &InConfig) {
    std::lock_guard Lock(getConfigMutex());
    if (configurationClosed() || InConfig.RefillBatchSize == 0) {
        return false;
    }

    getGlobalConfig() = InConfig;

    // P5: 元数据预算随引擎配置一并下发(预算配置关闭后不可再改).
    MetadataBudgetConfig BudgetConfig;
    BudgetConfig.CoreBudgetBytes     = InConfig.MetadataCoreBudgetBytes;
    BudgetConfig.ObserverBudgetBytes = InConfig.MetadataObserverBudgetBytes;
    MetadataBudget::configureBeforeFirstUse(
        BudgetConfig,
        InConfig.MetadataBudgetEnforced
            ? EMetadataBudgetMode::Enforced
            : EMetadataBudgetMode::AccountingOnly);

    return true;
}

DedicatedMapNodePool &getDedicatedMapNodePool() noexcept {
    static DedicatedMapNodePool Pool;
    return Pool;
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

bool MemoryAllocatorEngine::loadSmallGuardLayout(AllocationContext &Context, const CentralPool::BlockProbe &Probe) noexcept {
    if (Probe.UserOffset != SmallGuardOffset || Probe.BlockSize < SmallGuardOffset) {
        emitValidationFailure(Context);
        return false;
    }
    const auto *Header = smallGuardHeader(Probe);
    if (!Header) {
        if (reinterpret_cast<const DebugHeader *>(Probe.RawPtr)->Magic != DebugHeaderMagic) {
            emitDoubleFreeEvent(Context);
        } else {
            emitGuardCorruption(Context);
        }
        return false;
    }

    Context.Descriptor.Size      = Header->RequestedSize;
    Context.Layout.HeaderSize    = sizeof(DebugHeader);
    Context.Descriptor.Alignment = Header->RequestedAlignment;
    Context.Layout.FrontGuard    = GuardBytes;
    Context.Layout.BackGuard     = GuardBytes;
    Context.Layout.RequestedSize = Header->RequestedSize;
    return true;
}

std::uint16_t MemoryAllocatorEngine::callerClassIndexFor(const AllocationDescriptor &Descriptor) noexcept {
    // 镜像 buildLayout 的小对象 class 推导(含守卫头/前后守卫的对齐语义):
    // 用于释放路径判定"调用方尺寸与真实 class 是否一致"(quarantine 决策).
    // 与 buildLayout 不一致则会导致正确尺寸的释放被误判为失配而绕过
    // quarantine, UAF 检测失效.
    if (Descriptor.Size == 0 ||
        Descriptor.Size > MaxSmallAllocation ||
        Descriptor.Alignment > SmallBlockAlignment ||
        !isPowerOfTwo(Descriptor.Alignment)) {
        // 非 2 的幂对齐在 buildLayout 前即被拒绝: 视为失配, 走绕过路径.
        return InvalidSizeClass;
    }

    size_t Prefix = 0;
    if constexpr (MemoryCompileEnableDebugGuards) {
        Prefix = SmallGuardOffset;
    }

    const size_t UserOffset = alignup(Prefix, Descriptor.Alignment);
    size_t       Total      = UserOffset + Descriptor.Size;
    if constexpr (MemoryCompileEnableDebugGuards) {
        Total += GuardBytes;
    }

    return sizeToClassIndex(Total);
}

bool MemoryAllocatorEngine::validDedicatedGuards(const DedicatedAllocation &Record, const void *Ptr) noexcept {
    if (!fitsGuardedPayload(Record.Region.ReservedSize, Record.UserOffset, Record.RequestedSize) ||
        Record.Region.Base + Record.UserOffset != Ptr) {
        return false;
    }
    const auto &Header = *reinterpret_cast<const DebugHeader *>(Record.Region.Base);
    return validGuardHeader(Header, Record.Region.ReservedSize, Record.UserOffset, InvalidSizeClass,
                            MaxSupportedAlignment) && Header.RequestedSize == Record.RequestedSize &&
           Header.RequestedAlignment == Record.RequestedAlignment;
}

bool MemoryAllocatorEngine::notifyInPlaceRealloc(void* Ptr, const size_t NewSize) noexcept {
    const auto Probe = CentralPool.probeBlock(Ptr);
    if (Probe.Valid) {
        if constexpr (MemoryCompileEnableDebugGuards) {
            const auto *Header = smallGuardHeader(Probe);
            if (!Header || !fitsGuardedPayload(Probe.BlockSize, Probe.UserOffset, NewSize) ||
                !guardsIntact(Ptr, Header->RequestedSize)) {
                return false;
            }
            std::memset(static_cast<std::byte *>(Ptr) + NewSize, BackGuardPattern, GuardBytes);
            reinterpret_cast<DebugHeader *>(Probe.RawPtr)->RequestedSize = NewSize;
            return true;
        }
        return Probe.UserOffset == 0 && NewSize <= Probe.BlockSize;
    }
    auto &Shard = getDedicatedAllocationShard(Ptr);
    std::lock_guard Lock(Shard.Mutex);
    const auto It = Shard.Allocations.find(dedicatedAllocationKey(Ptr));
    if (It == Shard.Allocations.end()) {
        return false;
    }
    auto &Record = It->second->Record;
    if constexpr (MemoryCompileEnableDebugGuards) {
        if (!validDedicatedGuards(Record, Ptr) || !fitsGuardedPayload(Record.Region.ReservedSize, Record.UserOffset, NewSize) ||
            !guardsIntact(Ptr, Record.RequestedSize)) {
            return false;
        }
        std::memset(static_cast<std::byte *>(Ptr) + NewSize, BackGuardPattern, GuardBytes);
        reinterpret_cast<DebugHeader *>(Record.Region.Base)->RequestedSize = NewSize;
    } else if (NewSize > Record.Region.ReservedSize - Record.UserOffset) {
        return false;
    }
    Record.RequestedSize = NewSize;
    return true;
}

bool MemoryAllocatorEngine::validateReallocSource(void* Ptr, const size_t OldSize) noexcept {
    // H2: realloc 源校验 —— 野指针/已释放指针失败关闭, 杜绝"原地返回
    // 悬空指针"与"memcpy 越界读旧块". nullptr 与零尺寸哨兵由门面先行
    // 处理(仅 0 字节拷贝语义), 直接视为已知.
    if (!Ptr || isZeroSizeAllocationPointer(Ptr)) {
        return OldSize == 0;
    }

    // 小对象: 页表反查确认归属; 守卫构建下进一步校验 header 完好且
    // 调用方声明尺寸不超分配时记录的真实请求尺寸.
    const CentralPool::BlockProbe Probe = CentralPool.probeBlock(Ptr);
    if (Probe.Valid) {
        if constexpr (MemoryCompileEnableDebugGuards) {
            const auto *Header = smallGuardHeader(Probe);
            return Header && OldSize <= Header->RequestedSize && guardsIntact(Ptr, Header->RequestedSize);
        }
        else {
            return Probe.UserOffset == 0 && OldSize <= Probe.BlockSize;
        }
    }

    // 大对象/高对齐: dedicated 表按指针反查.
    DedicatedAllocationShard &Shard = getDedicatedAllocationShard(Ptr);
    std::lock_guard           Lock(Shard.Mutex);
    const auto                It = Shard.Allocations.find(dedicatedAllocationKey(Ptr));
    if (It == Shard.Allocations.end()) {
        return false;
    }

    if constexpr (MemoryCompileEnableDebugGuards) {
        if (!validDedicatedGuards(It->second->Record, Ptr) || !guardsIntact(Ptr, It->second->Record.RequestedSize)) {
            return false;
        }
    }
    return OldSize <= It->second->Record.RequestedSize;
}

size_t MemoryAllocatorEngine::getAllocationUsableSize(void* Ptr) noexcept {
    if (!Ptr || isZeroSizeAllocationPointer(Ptr)) {
        return 0;
    }

    // 小对象: 页表反查真实块.
    const CentralPool::BlockProbe Probe = CentralPool.probeBlock(Ptr);
    if (Probe.Valid) {
        if constexpr (MemoryCompileEnableDebugGuards) {
            const auto *Header = smallGuardHeader(Probe);
            if (!Header) {
                return 0; // 已释放/无效块
            }
            // 守卫构建: 连续可用区止于后置守卫起点, 即分配时记录的请求
            // 尺寸(类内请求尺寸之后的 slack 之前隔着 16B 后置守卫, 不可
            // 并入连续范围, 否则容器会写穿守卫).
            return Header->RequestedSize;
        }
        // Release: 无守卫, 整个块(用户偏移之后)都可安全写入.
        if (Probe.BlockSize <= Probe.UserOffset) {
            return 0;
        }
        return Probe.BlockSize - Probe.UserOffset;
    }

    // 大对象/高对齐: dedicated 表按指针反查.
    DedicatedAllocationShard &Shard = getDedicatedAllocationShard(Ptr);
    std::lock_guard           Lock(Shard.Mutex);
    const auto                It = Shard.Allocations.find(dedicatedAllocationKey(Ptr));
    if (It == Shard.Allocations.end()) {
        return 0;
    }

    const DedicatedAllocation &Record = It->second->Record;
    if constexpr (MemoryCompileEnableDebugGuards) {
        if (!validDedicatedGuards(Record, Ptr)) {
            return 0;
        }
        return Record.RequestedSize;
    }

    if (Record.Region.ReservedSize <= Record.UserOffset) {
        return 0;
    }
    return Record.Region.ReservedSize - Record.UserOffset;
}

void MemoryAllocatorEngine::deallocateUnknown(void* Ptr) noexcept {
    if (!Ptr || isZeroSizeAllocationPointer(Ptr)) {
        return;
    }

    AllocationContext Context;
    Context.Descriptor.Alignment = alignof(std::max_align_t);
    Context.Runtime.UserPtr      = static_cast<std::byte *>(Ptr);
    prepareContext(Context, EventBus.hasObservers() && MemoryEventEmitDepth == 0);

    // 小对象: 页表反查定 class/尺寸后直接还入线程缓存(无锁快路径).
    const CentralPool::BlockProbe Probe = CentralPool.probeBlock(Ptr);
    if (Probe.Valid) {
        // 无尺寸释放: 以块尺寸作为统计口径的近似值(请求尺寸不可知).
        Context.Descriptor.Size = Probe.BlockSize;

        finishSmallFree<AllocationLifetime::Default>(Context, Probe);
        return;
    }

    // 大对象/高对齐: dedicated 表按指针反查(内部完成守卫销毁与 poison).
    releaseDedicatedBlock(Context);
}

MemoryEventBus &MemoryAllocatorEngine::getEventBus() noexcept {
    return EventBus;
}

std::uint32_t MemoryAllocatorEngine::getCurrentFrame() const noexcept {
    return CurrentFrame.load(std::memory_order_relaxed);
}

void MemoryAllocatorEngine::setCurrentFrame(const std::uint32_t Frame) noexcept {
    // 只记录帧号: 帧边界不再清空当前线程缓存(deferred 全回流 + freelist
    // 全 trim 会把线程缓存每帧清零, 下一帧分配全部 miss, 且与"帧分配器
    // 应保持工作集热度"的语义冲突). 需要确定性释放时显式调用
    // flushDeferredFrees() / flushCurrentThreadCache().
    CurrentFrame.store(Frame, std::memory_order_relaxed);
    static std::atomic_flag Draining = ATOMIC_FLAG_INIT;
    if (MemoryEventEmitDepth != 0 || Draining.test_and_set(std::memory_order_acquire)) {
        return;
    }
    MemoryEvent Event{};
    for (size_t Count = 0; Count < 256 && VirtualMemory::tryPopBackendEvent(Event); ++Count) {
        EventBus.emit(Event);
    }
    Draining.clear(std::memory_order_release);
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

        // 预热块暂存走引擎分配器(此前用系统堆 vector, 与自举语义不符).
        std::vector<void *, EngineAllocator<void *> > blocks;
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

namespace {
// 解析预热目标: 空 Sizes = 全部 size class; 否则按 size -> class 去重.
// 必须使用 callerClassIndexFor(镜像 buildLayout 的守卫/对齐语义), 而不是
// sizeToClassIndex(裸尺寸): 守卫构建下实际分配的 class 含 header+前后守卫,
// 用裸尺寸会预热到错误的 class, 运行期仍然 miss.
std::array<bool, NumSizeClasses> resolveWarmupClasses(const AllocatorWarmupPlan &Plan) {
    std::array<bool, NumSizeClasses> Selected{};
    if (Plan.Sizes.empty()) {
        Selected.fill(true);
        return Selected;
    }

    for (const uint32_t Size: Plan.Sizes) {
        AllocationDescriptor Descriptor;
        Descriptor.Size      = Size;
        Descriptor.Alignment = alignof(std::max_align_t);

        const std::uint16_t ClassIndex = MemoryAllocatorEngine::callerClassIndexFor(Descriptor);
        if (ClassIndex != InvalidSizeClass) {
            Selected[ClassIndex] = true;
        }
    }
    return Selected;
}
} // namespace

AllocatorWarmupResult MemoryAllocatorEngine::warmup(const AllocatorWarmupPlan &Plan) {
    AllocatorWarmupResult Result;

    const std::array<bool, NumSizeClasses> Selected = resolveWarmupClasses(Plan);

    // 1) 每个 (class, shard) 预创建 span: 把 mmap/commit/freelist 构建/页表注册
    //    这些一次性成本前移到启动阶段; 之后任何线程的首次分配都不再触发建 span.
    size_t RemainingBudget = Plan.MaxWarmupBytes;
    for (std::uint16_t ClassIndex = 0; ClassIndex < NumSizeClasses; ++ClassIndex) {
        if (!Selected[ClassIndex] || Plan.SpansPerShard == 0) {
            continue;
        }

        const SizeClass Info      = CentralPool.getSizeClassInfo(ClassIndex);
        const size_t    SpanBytes = static_cast<size_t>(Info.BlocksPerSpan) * Info.BlockSize;
        const size_t    Created   = CentralPool.warmupClass(ClassIndex, Plan.SpansPerShard, RemainingBudget);
        Result.SpansCreated += Created;
        Result.BytesWarmed  += Created * SpanBytes;
    }

    // 2) dedicated 大对象: 分配/释放 1MB 若干次, 填充 region cache, 使运行期
    //    大对象分配命中缓存(避免 reserve+commit/release 往返).
    if (Plan.WarmDedicated) {
        constexpr size_t WarmSize = 1024 * 1024;
        AllocationDescriptor Descriptor;
        Descriptor.Size      = WarmSize;
        Descriptor.Alignment = alignof(std::max_align_t);

        for (int Round = 0; Round < 4; ++Round) {
            void* Ptr = allocateWithLifetime<AllocationLifetime::Default>(Descriptor);
            if (!Ptr) {
                break;
            }
            deallocateWithLifetime<AllocationLifetime::Default>(Ptr, Descriptor);
            ++Result.DedicatedWarmed;
        }
    }

    // 3) 当前线程缓存预填(worker 线程各自调用 warmupThreadCache()).
    if (Plan.BlocksPerThreadCache > 0) {
        const AllocatorWarmupResult Tls = warmupThreadCache(Plan);
        Result.BlocksFilled += Tls.BlocksFilled;
    }

    flushQuarantine();
    return Result;
}

AllocatorWarmupResult MemoryAllocatorEngine::warmupThreadCache(const AllocatorWarmupPlan &Plan) {
    AllocatorWarmupResult Result;
    if (Plan.BlocksPerThreadCache == 0) {
        return Result;
    }

    const std::array<bool, NumSizeClasses> Selected = resolveWarmupClasses(Plan);
    ThreadCache &Cache = ThreadCacheRegistry::self();

    // 预填总量受线程缓存预算约束, 避免刚填满就被下一次释放 trim 掉.
    size_t FilledBytes = 0;
    for (std::uint16_t ClassIndex = 0; ClassIndex < NumSizeClasses; ++ClassIndex) {
        if (!Selected[ClassIndex]) {
            continue;
        }

        const size_t BlockSize = classIndexToSize(ClassIndex);
        if (Config.ThreadCacheMaxBytes != 0 && FilledBytes + BlockSize > Config.ThreadCacheMaxBytes) {
            break;
        }

        const std::uint32_t Filled = Cache.prefill(ClassIndex, Plan.BlocksPerThreadCache);
        Result.BlocksFilled += Filled;
        FilledBytes += static_cast<size_t>(Filled) * BlockSize;
    }

    return Result;
}

void MemoryAllocatorEngine::flushDeferredFrees() noexcept {
    flushQuarantine();
    ThreadCacheRegistry::onThreadIdle();
    // P4: 块全部回流中央池后, 把空闲率 100% 的 span/dedicated 元数据 chunk
    // 整块归还系统(内部为空闲 chunk 扫描, 无空闲 chunk 时近零开销).
    CentralPool.shrinkSpanPool();
    shrinkDedicatedNodePools();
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
        // 免锁读取: 各分片在 emplace/erase 时维护 ActiveCount 原子,
        // HUD/遥测轮询不再拿 64 把自旋锁与分配路径互卡.
        for (size_t I = 0; I < ActiveDedicatedShardCount; ++I) {
            Stats.DedicatedAllocationCount +=
                DedicatedAllocationShards[I].ActiveCount.load(std::memory_order_relaxed);
        }
    }

    {
        // 活跃桶数与缓存字节均为免锁原子(在桶 0→1/1→0 转移时维护).
        Stats.DedicatedCacheBucketCount =
            DedicatedCacheActiveBuckets.load(std::memory_order_relaxed);
        Stats.DedicatedCacheBytes = DedicatedCacheBytes.load(std::memory_order_relaxed);
    }

    {
        for (size_t I = 0; I < ActiveQuarantineShardCount; ++I) {
            QuarantineShard &Shard     = QuarantineShards[I];
            Stats.QuarantineEntryCount += Shard.Entries.getSize();
            Stats.QuarantineBytes      += Shard.Bytes.load(std::memory_order_relaxed);
        }
    }

    // P5: 元数据预算统计(与游戏内存严格分账).
    Stats.MetadataBudget = MetadataBudget::self().getStats();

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

bool &MemoryAllocatorEngine::configurationClosed() {
    static bool Value = false;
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

void MemoryAllocatorEngine::prepareContext(AllocationContext &Context, bool FillObserverMetadata) {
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

    // 对齐上限(1MB): 超限会导致 dedicated 预留"请求尺寸+对齐"的地址空间
    // 并整体提交(1GB 对齐 → 1GB+ commit, Windows 直接失败), 按
    // value_too_large 拒绝.
    if (Context.Descriptor.Alignment > MaxSupportedAlignment) {
        Context.Result.ErrorCode = std::make_error_code(std::errc::value_too_large);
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
        Context.Layout.FrontGuard = GuardBytes;
        Context.Layout.BackGuard  = GuardBytes;
    }

    const size_t Prefix  = Context.Layout.HeaderSize + Context.Layout.FrontGuard;
    Context.Layout.UserOffset = MemoryCompileEnableDebugGuards && Context.Descriptor.Alignment <= SmallBlockAlignment
                                    ? SmallGuardOffset : alignup(Prefix, Context.Descriptor.Alignment);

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

    if (ReserveBytes > std::numeric_limits<size_t>::max() - (pageSize - 1)) {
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
                        Context.Runtime.UserPtr - Context.Layout.FrontGuard,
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
        auto *Header = reinterpret_cast<DebugHeader *>(Context.Runtime.RawPtr);
        const size_t PoisonBytes = Context.Layout.RequestedSize;
        Header->Magic = 0;
        if (!guardsIntact(Context.Runtime.UserPtr, PoisonBytes)) {
            emitGuardCorruption(Context);
        }
        std::memset(Context.Runtime.UserPtr, FreedPattern, PoisonBytes);
    }
}

// ---- dedicated 大对象 ----------------------------------------------------------

void MemoryAllocatorEngine::releaseDedicatedBlock(AllocationContext &Context) noexcept {
    DedicatedAllocation Record;
    {
        DedicatedAllocationShard &Shard = getDedicatedAllocationShard(Context.Runtime.UserPtr);

        std::unique_lock Lock(Shard.Mutex);

        const uint64_t Key = dedicatedAllocationKey(Context.Runtime.UserPtr);
        const auto     It  = Shard.Allocations.find(Key);
        if (It == Shard.Allocations.end()) {
            Lock.unlock();
            emitValidationFailure(Context);
            return;
        }

        DedicatedAllocationNode* Node = It->second;
        Record                        = Node->Record;
        if constexpr (MemoryCompileEnableDebugGuards) {
            if (!validDedicatedGuards(Record, Context.Runtime.UserPtr)) {
                Lock.unlock();
                emitGuardCorruption(Context);
                return;
            }
            Context.Layout.HeaderSize = sizeof(DebugHeader);
            Context.Layout.FrontGuard = GuardBytes;
            Context.Layout.BackGuard = GuardBytes;
        }
        Shard.Allocations.erase(It);
        if (Shard.ActiveCount.load(std::memory_order_relaxed) > 0) {
            Shard.ActiveCount.fetch_sub(1, std::memory_order_relaxed);
        }
        releaseDedicatedAllocationNode(Node);
    }

    Context.Layout.UserOffset    = Record.UserOffset;
    Context.Layout.RequestedSize = Record.RequestedSize;
    Context.Layout.TotalSize     = Record.Region.ReservedSize;
    Context.Descriptor.Size      = Record.RequestedSize;
    Context.Descriptor.Alignment = Record.RequestedAlignment;
    Context.Runtime.RawPtr       = Record.Region.Base;
    Context.Runtime.IsFromOS     = true;

    destroyLayout(Context);

    VirtualRegion Region = Record.Region;
    emitDeallocationEvent(Context);
    releaseDedicatedRegion(Region, Record.Lifetime);
}

void MemoryAllocatorEngine::releaseDedicatedRegion(VirtualRegion &Region, const AllocationLifetime Lifetime) noexcept {
    if (!Region.isValid()) {
        return;
    }

    // Default/Transient 均复用 region cache(大对象 churn 省 syscall);
    // Persistent 语义为长生命周期, 直接归还地址空间.
    if (!Region.HugePage && Config.EnableDedicatedRegionCache && Lifetime != AllocationLifetime::Persistent) {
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
            // L5: 与 acquire 侧对称, 本桶满/超总预算时【continue】探测相邻桶,
            // 而不是 break 放弃整个缓存(此前前 4 个探测桶恰好占满时, 本可
            // 容纳的区域也会被直接归还系统, 缓存命中率受损).
            if (Bucket.Count >= BucketLimit) {
                continue;
            }

            const size_t CurrentCachedBytes = DedicatedCacheBytes.load(std::memory_order_relaxed);
            if (CurrentCachedBytes + Region.ReservedSize > Config.DedicatedRegionCacheLimitBytes) {
                continue;
            }

            INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::DedicatedCacheRecycle);

            if (!VirtualMemory::decommit(Region, 0, Region.ReservedSize)) {
                break;
            }
            const bool WasEmpty = Bucket.Count == 0;
            Bucket.Regions[Bucket.Count++] = Region;
            if (WasEmpty) {
                DedicatedCacheActiveBuckets.fetch_add(1, std::memory_order_relaxed);
            }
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
    // 只排空当前线程的 quarantine 分片: 其他分片由各自拥有线程在
    // onThreadExit / flushDeferredFrees 时排空. 旧实现由单个调用线程强排
    // 全部分片, 工作线程退出或帧边界时替所有线程买单(毫秒级卡顿源).
    QuarantineShard &Shard = getQuarantineShardForCurrentThread();
    drainQuarantineShard(Shard, true);
}

// ---- 事件广播 ------------------------------------------------------------------

void MemoryAllocatorEngine::emitAllocationEvent(AllocationContext &Context) {
    Context.Stage = AllocationStage::Notify;
    if (!EventBus.hasObservers() || MemoryEventEmitDepth > 0) {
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
    if (!EventBus.hasObservers() || MemoryEventEmitDepth > 0) {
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
    if (!EventBus.hasObservers() || MemoryEventEmitDepth > 0) {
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
    if (!EventBus.hasObservers() || MemoryEventEmitDepth > 0) {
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

void MemoryAllocatorEngine::emitDoubleFreeEvent(AllocationContext &Context) noexcept {
    if (!EventBus.hasObservers() || MemoryEventEmitDepth > 0) {
        return;
    }

    MemoryEvent Event;
    Event.Type         = MemoryEventType::DoubleFree;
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

void MemoryAllocatorEngine::emitUseAfterFree(const SmallBlockQuarantineEntry &Entry) noexcept {    if (!EventBus.hasObservers() || MemoryEventEmitDepth > 0) {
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
        // P4: 空闲计数维护(不变量: 节点只在属主 chunk 分片的自由链中).
        const uintptr_t Address = reinterpret_cast<uintptr_t>(Node);
        for (DedicatedAllocationNodeChunk* Chunk = Pool.Chunks; Chunk; Chunk = Chunk->Next) {
            const uintptr_t Begin = reinterpret_cast<uintptr_t>(Chunk->Nodes);
            const uintptr_t End   = Begin + Chunk->NodeCount * sizeof(DedicatedAllocationNode);
            if (Address >= Begin && Address < End) {
                if (Chunk->FreeCount.load(std::memory_order_relaxed) > 0) {
                    Chunk->FreeCount.fetch_sub(1, std::memory_order_relaxed);
                }
                break;
            }
        }
    }
    return Node;
}

void MemoryAllocatorEngine::releaseDedicatedAllocationNode(DedicatedAllocationNode* Node) noexcept {
    if (!Node) {
        return;
    }

    // P4: 节点回到【属主 chunk 的分片】(跨线程释放亦然), 保证 chunk 内节点
    // 不跨分片散布, 空闲计数精确, 整块回缩可行.
    const uintptr_t Address = reinterpret_cast<uintptr_t>(Node);
    for (DedicatedNodePoolShard &Pool : DedicatedNodePools) {
        std::lock_guard<SpinLock> Lock(Pool.Mutex);
        for (DedicatedAllocationNodeChunk* Chunk = Pool.Chunks; Chunk; Chunk = Chunk->Next) {
            const uintptr_t Begin = reinterpret_cast<uintptr_t>(Chunk->Nodes);
            const uintptr_t End   = Begin + Chunk->NodeCount * sizeof(DedicatedAllocationNode);
            if (Address < Begin || Address >= End) {
                continue;
            }
            Node->Record   = {};
            Node->NextFree = Pool.FreeList;
            Pool.FreeList  = Node;
            if (Chunk->FreeCount.load(std::memory_order_relaxed) < Chunk->NodeCount) {
                Chunk->FreeCount.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
    }

    // 防御: 归属不可考(不应发生)——退回当前线程分片, 维持旧语义.
    DedicatedNodePoolShard &  Pool = DedicatedNodePools[dedicatedNodePoolShardIndexForCurrentThread()];
    std::lock_guard<SpinLock> Lock(Pool.Mutex);
    Node->Record   = {};
    Node->NextFree = Pool.FreeList;
    Pool.FreeList  = Node;
}

bool MemoryAllocatorEngine::growDedicatedNodePoolLocked(DedicatedNodePoolShard &Pool) {
    constexpr size_t ChunkNodeCount = MemoryFacadeDedicatedNodeChunkSize;

    // P1/P4: 节点数组与 chunk 头同驻一个独占 region(元数据预算, 不走系统
    //        new 与单调 BootstrapArena): 全局 new/delete 被替换后无自递归/
    //        自锁, 且整块空闲时可归还系统(见 shrinkDedicatedNodePools).
    const size_t HeaderBytes = alignup(sizeof(DedicatedAllocationNodeChunk), alignof(DedicatedAllocationNode));
    const size_t RegionBytes = HeaderBytes + sizeof(DedicatedAllocationNode) * ChunkNodeCount;
    const MetadataChunk ChunkMemory = MetadataBudget::self().acquireChunk(
        EMetadataCategory::DedicatedNode, RegionBytes, alignof(std::max_align_t));
    if (!ChunkMemory.isValid()) {
        return false;
    }

    auto* Chunk = new (ChunkMemory.Base) DedicatedAllocationNodeChunk();
    Chunk->Nodes     = reinterpret_cast<DedicatedAllocationNode *>(
        static_cast<std::byte *>(ChunkMemory.Base) + HeaderBytes);
    Chunk->Memory    = ChunkMemory;
    Chunk->NodeCount = ChunkNodeCount;
    Chunk->FreeCount.store(ChunkNodeCount, std::memory_order_relaxed);

    for (size_t I = 0; I < ChunkNodeCount; ++I) {
        Chunk->Nodes[I].Record   = {};
        Chunk->Nodes[I].NextFree = Pool.FreeList;
        Pool.FreeList            = &Chunk->Nodes[I];
    }

    Chunk->Next = Pool.Chunks;
    Pool.Chunks = Chunk;
    return true;
}

void MemoryAllocatorEngine::shrinkDedicatedNodePools() noexcept {
    // P4: 空闲率 100% 的 chunk(全部节点都在本分片自由链)整块归还元数据预算.
    for (DedicatedNodePoolShard &Pool : DedicatedNodePools) {
        DedicatedAllocationNodeChunk *ToRelease = nullptr;
        {
            std::lock_guard<SpinLock> Lock(Pool.Mutex);
            DedicatedAllocationNodeChunk **Link = &Pool.Chunks;
            while (*Link) {
                DedicatedAllocationNodeChunk *Chunk = *Link;
                if (Chunk->FreeCount.load(std::memory_order_relaxed) != Chunk->NodeCount) {
                    Link = &Chunk->Next;
                    continue;
                }

                // 重建自由链: 摘除属于该 chunk 的全部节点(随 region 一起归还).
                DedicatedAllocationNode *Kept = nullptr;
                DedicatedAllocationNode *Node = Pool.FreeList;
                Pool.FreeList                 = nullptr;
                const uintptr_t Begin = reinterpret_cast<uintptr_t>(Chunk->Nodes);
                const uintptr_t End   = Begin + Chunk->NodeCount * sizeof(DedicatedAllocationNode);
                while (Node) {
                    DedicatedAllocationNode *Next = Node->NextFree;
                    const uintptr_t Address = reinterpret_cast<uintptr_t>(Node);
                    if (Address < Begin || Address >= End) {
                        Node->NextFree = Kept;
                        Kept           = Node;
                    }
                    Node = Next;
                }
                Pool.FreeList = Kept;

                *Link = Chunk->Next;
                Chunk->Next = nullptr;
                ToRelease   = Chunk;
                break;
            }
        }
        if (ToRelease) {
            MetadataBudget::self().releaseChunk(EMetadataCategory::DedicatedNode, ToRelease->Memory);
        }
    }
}

void MemoryAllocatorEngine::releaseDedicatedNodeChunks() noexcept {
    // chunk 内存来自元数据预算(独占 region), 整块归还系统.
    for (DedicatedNodePoolShard &Pool: DedicatedNodePools) {
        std::lock_guard<SpinLock> Lock(Pool.Mutex);
        DedicatedAllocationNodeChunk *Chunk = Pool.Chunks;
        Pool.Chunks   = nullptr;
        Pool.FreeList = nullptr;
        while (Chunk) {
            DedicatedAllocationNodeChunk *Next = Chunk->Next;
            MetadataBudget::self().releaseChunk(EMetadataCategory::DedicatedNode, Chunk->Memory);
            Chunk = Next;
        }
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
