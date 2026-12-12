//
// MetadataBudget.cpp — MetadataBudget 非内联实现.
//
// 两段式自举隔离: AccountingOnly 模式直通 BootstrapArena(只记账, 行为与
// 现状一致); Enforced 模式走自有 chunk arena —— reserve/commit 直接经
// VirtualMemory, 绕过 PageAllocator/CentralPool/引擎管线, 元数据分配因此
// 绝不会重入分配器、不会被事件总线广播、不会被 tracker 记账.
//

#include <infra/memory/detail/MetadataBudget.hpp>

#include <infra/common/Basic.hpp>
#include <infra/memory/detail/VirtualMemory.hpp>

namespace infra::impl{
namespace {
[[nodiscard]] size_t normalizeRequestSize(const size_t Size) noexcept {
    return Size == 0 ? 1 : Size;
}

[[nodiscard]] size_t normalizeRequestAlignment(size_t Alignment) noexcept {
    if (Alignment < alignof(std::max_align_t)) {
        Alignment = alignof(std::max_align_t);
    }
    return Alignment;
}
} // namespace

bool MetadataBudget::configureBeforeFirstUse(const MetadataBudgetConfig &InConfig, const EMetadataBudgetMode InMode) {
    MetadataBudget &Budget = self();
    std::lock_guard Lock(Budget.GrowMutex);
    if (Budget.ConfigurationClosed.load(std::memory_order_relaxed)) {
        return false;
    }
    // 无效配置拒绝: 0 预算视为未配置(与引擎 RefillBatchSize==0 的校验同风格).
    if (InConfig.CoreBudgetBytes == 0 || InConfig.ChunkBytes < MetadataBudgetMinChunkBytes) {
        return false;
    }

    Budget.Config = InConfig;
    Budget.Mode   = InMode;
    Budget.ConfigurationClosed.store(true, std::memory_order_release);
    return true;
}

bool MetadataBudget::checkBudget(const EMetadataCategory Cat, const size_t Bytes) const noexcept {
    // AccountingOnly 无硬拒绝(与现状行为一致), 注入钩子仅在 Enforced 生效.
    if (Mode == EMetadataBudgetMode::AccountingOnly) {
        return true;
    }

    const size_t CategoryLimit = getLimit(Cat);
    const size_t CategoryUsed  = getUsed(Cat);
    if (Bytes > CategoryLimit || CategoryUsed > CategoryLimit - Bytes) {
        RejectedCount.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    const size_t TotalLimit = getTotalLimit();
    const size_t TotalNow   = getTotalUsed();
    if (Bytes > TotalLimit || TotalNow > TotalLimit - Bytes) {
        RejectedCount.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

#if INFRA_MEM_METADATA_BUDGET_TEST_HOOKS
    // B5 修复: 用 CAS 原子扣减注入计数, 避免并发下 fetch_sub 从 0 回绕到
    // UINT64_MAX 导致该类被永久拒绝.
    std::atomic<uint64_t> &Remaining = RejectionInjectionRemaining[static_cast<size_t>(Cat)];
    for (;;) {
        uint64_t Cur = Remaining.load(std::memory_order_relaxed);
        if (Cur == 0) {
            break;
        }
        if (Remaining.compare_exchange_weak(Cur, Cur - 1,
                                            std::memory_order_relaxed,
                                            std::memory_order_relaxed)) {
            RejectedCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }
#endif

    return true;
}

void *MetadataBudget::tryBumpCurrentChunk(const EMetadataCategory Cat, const size_t Size, const size_t Alignment) noexcept {
    Chunk *Current = CurrentChunks[static_cast<size_t>(Cat)].load(std::memory_order_acquire);
    if (!Current) [[unlikely]] {
        return nullptr;
    }

    for (;;) {
        size_t Cur = Current->Offset.load(std::memory_order_relaxed);
        if (Cur > Current->Capacity) [[unlikely]] {
            return nullptr;
        }

        // 对齐填充: 与 BootstrapArena::allocate 同构; (Alignment - (Addr & Mask)) & Mask
        // 等价于 (-Addr) & Mask, 但避免对无符号取负(MSVC C4146).
        const size_t Padding =
            (Alignment - (reinterpret_cast<uintptr_t>(Current->Data + Cur) & (Alignment - 1))) &
            (Alignment - 1);
        const size_t Consumed = Padding + Size;
        if (Consumed > Current->Capacity - Cur) [[unlikely]] {
            return nullptr;
        }

        // 无锁 CAS 抢占块内空间(与 BootstrapArena::allocate 同构).
        if (Current->Offset.compare_exchange_weak(
                Cur,
                Cur + Consumed,
                std::memory_order_relaxed,
                std::memory_order_relaxed)) {
            return Current->Data + Cur + Padding;
        }
    }
}

bool MetadataBudget::growLocked(const EMetadataCategory Cat, const size_t MinBytes) noexcept {
    const size_t PageSize       = VirtualMemory::getSystemPageSize();
    constexpr size_t HeaderSize = alignup(sizeof(Chunk), alignof(Chunk));
    size_t           PayloadBytes = MinBytes > Config.ChunkBytes ? MinBytes : Config.ChunkBytes;
    if (PayloadBytes < MetadataBudgetMinChunkBytes) {
        PayloadBytes = MetadataBudgetMinChunkBytes;
    }
    if (PayloadBytes > std::numeric_limits<size_t>::max() - HeaderSize - (PageSize - 1)) {
        return false;
    }
    const size_t TotalBytes = alignup(HeaderSize + PayloadBytes, PageSize);

    // 直接向 OS 拿地址空间(绕过引擎管线; 自举隔离).
    VirtualRegion Region = VirtualMemory::reserve(TotalBytes, false, -1);
    if (!Region.isValid()) {
        return false;
    }
    if (!VirtualMemory::commit(Region, 0, Region.ReservedSize)) {
        VirtualMemory::release(Region);
        return false;
    }

    std::byte *Base     = Region.Base;
    std::byte *Payload  = Base + HeaderSize;
    const size_t Capacity = Region.ReservedSize - HeaderSize;

    auto *NewChunk     = new (Base) Chunk{};
    NewChunk->Data     = Payload;
    NewChunk->Capacity = Capacity;
    NewChunk->Next     = ChunkLists[static_cast<size_t>(Cat)];
    ChunkLists[static_cast<size_t>(Cat)] = NewChunk;

    Cells[static_cast<size_t>(Cat)].ChunkCount.fetch_add(1, std::memory_order_relaxed);

    // release 语义: 其他线程经 acquire 看到新 chunk 时, 上述初始化已可见.
    CurrentChunks[static_cast<size_t>(Cat)].store(NewChunk, std::memory_order_release);
    return true;
}

void *MetadataBudget::acquire(const EMetadataCategory Cat, const size_t InSize, const size_t InAlignment) noexcept {
    const size_t Size      = normalizeRequestSize(InSize);
    const size_t Alignment = normalizeRequestAlignment(InAlignment);
    if ((Alignment & (Alignment - 1)) != 0 || Size > std::numeric_limits<size_t>::max() - (Alignment - 1)) {
        return nullptr;
    }

    if (Mode == EMetadataBudgetMode::AccountingOnly) {
        void *Ptr = BootstrapArena::self().allocate(Size, Alignment);
        if (Ptr) {
            accountAllocation(Cat, Size);
        }
        return Ptr;
    }

    if (!checkBudget(Cat, Size)) {
        return nullptr;
    }

    // B2 修复: 原子预留预算(消除 check-then-act 竞态), 峰值同步更新.
    if (!reserveBudget(Cat, Size)) {
        return nullptr;
    }

    void *Ptr = tryBumpCurrentChunk(Cat, Size, Alignment);
    if (!Ptr) [[unlikely]] {
        std::lock_guard Lock(GrowMutex);
        // double-check: 等锁期间其他线程可能已扩容.
        Ptr = tryBumpCurrentChunk(Cat, Size, Alignment);
        if (!Ptr) {
            if (!growLocked(Cat, Size + (Alignment - 1))) {
                accountDeallocation(Cat, Size); // 回滚预算预留
                return nullptr;
            }
            Ptr = tryBumpCurrentChunk(Cat, Size, Alignment);
            if (!Ptr) {
                accountDeallocation(Cat, Size); // 回滚预算预留
                return nullptr;
            }
        }
    }

    return Ptr;
}

void MetadataBudget::release(const EMetadataCategory Cat, void *Ptr, const size_t Size) noexcept {
    if (!Ptr || Size == 0) {
        return;
    }
    // bump arena 单调不回缩: 仅扣账; 整块回收用 releaseChunk.
    accountDeallocation(Cat, Size);
}

MetadataChunk MetadataBudget::acquireChunk(const EMetadataCategory Cat, const size_t InBytes, const size_t InAlignment) noexcept {
    const size_t Bytes     = normalizeRequestSize(InBytes);
    const size_t Alignment = normalizeRequestAlignment(InAlignment);
    if ((Alignment & (Alignment - 1)) != 0) {
        return {};
    }

    const size_t PageSize = VirtualMemory::getSystemPageSize();
    if (Alignment > PageSize || Bytes > std::numeric_limits<size_t>::max() - (PageSize - 1)) {
        return {};
    }

    if (Mode == EMetadataBudgetMode::AccountingOnly) {
        void *Ptr = BootstrapArena::self().allocate(Bytes, Alignment);
        if (!Ptr) {
            return {};
        }
        accountAllocation(Cat, Bytes);
        Cells[static_cast<size_t>(Cat)].BulkCount.fetch_add(1, std::memory_order_relaxed);
        return MetadataChunk{Ptr, Bytes};
    }

    // 记账/预检口径与返回句柄的 ReservedSize 严格一致: 实际向 OS 预留的是
    // 页对齐后的字节数, 若按原始请求字节记账而 releaseChunk 按 ReservedSize
    // 扣减, 非页对齐请求会"多扣少记", 最终把其他存活元数据的记账也抹掉.
    const size_t Rounded = alignup(Bytes, PageSize);

    if (!checkBudget(Cat, Rounded)) {
        return {};
    }

    // B2 修复: 原子预留(消除 check-then-act), 失败路径回滚.
    if (!reserveBudget(Cat, Rounded)) {
        return {};
    }

    VirtualRegion Region = VirtualMemory::reserveAndCommit(Rounded, false, -1);
    if (!Region.isValid()) {
        accountDeallocation(Cat, Rounded); // 回滚预算预留
        return {};
    }

    Cells[static_cast<size_t>(Cat)].BulkCount.fetch_add(1, std::memory_order_relaxed);
    return MetadataChunk{Region.Base, Region.ReservedSize};
}

void MetadataBudget::releaseChunk(const EMetadataCategory Cat, const MetadataChunk &Chunk) noexcept {
    if (!Chunk.isValid()) {
        return;
    }

    // 先把句柄字段拷贝到局部: 调用方可能把 MetadataChunk 嵌在待归还的 region
    // 内部(如 DedicatedAllocationNodeChunk::Memory), unmap 后再读引用即为 UAF.
    void *      Base  = Chunk.Base;
    const size_t Bytes = Chunk.Bytes;

    if (Mode == EMetadataBudgetMode::Enforced) {
        VirtualRegion Region;
        Region.Base         = static_cast<std::byte *>(Base);
        Region.ReservedSize = Bytes;
        VirtualMemory::release(Region);
    }

    accountDeallocation(Cat, Bytes);
    CategoryCell &Cell = Cells[static_cast<size_t>(Cat)];
    if (Cell.BulkCount.load(std::memory_order_relaxed) > 0) {
        Cell.BulkCount.fetch_sub(1, std::memory_order_relaxed);
    }
}

#if INFRA_MEM_METADATA_BUDGET_TEST_HOOKS
void MetadataBudget::injectRejection(const EMetadataCategory Cat, const uint64_t RejectCount) noexcept {
    self().RejectionInjectionRemaining[static_cast<size_t>(Cat)].store(RejectCount, std::memory_order_relaxed);
}

void MetadataBudget::clearRejectionInjection() noexcept {
    for (auto &Remaining : self().RejectionInjectionRemaining) {
        Remaining.store(0, std::memory_order_relaxed);
    }
}
#endif

} // namespace infra::impl
