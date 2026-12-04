//
// ScratchAllocator.cpp — 每线程双缓冲 bump 帧分配器实现.
//
// 依赖关系(接入点):
//   * slab backing —— AllocatorFacade::acquirePages / releasePages(PageAllocator);
//   * 溢出大块     —— AllocatorFacade::allocateTransient / deallocateTransient(通用堆);
//   * slab 元数据  —— BootstrapArena(单调, 对象经空闲池跨帧复用);
//   * 帧号         —— 独立全局原子, 与 AllocatorFacade::setCurrentFrame 解耦.
//

#include <infra/memory/ScratchAllocator.hpp>
#include <infra/memory/detail/ScratchAllocator.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/memory/detail/BootstrapAllocator.hpp>
#include <infra/common/Basic.hpp>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>

namespace infra::mem{

ScratchThreadState &scratchTls() noexcept {
    static thread_local ScratchThreadState State{};
    return State;
}

} // namespace infra::mem

namespace infra{

using mem::PageSpan;
using mem::ScratchFrame;
using mem::ScratchOverflowBlock;
using mem::ScratchSlab;
using mem::ScratchThreadState;

namespace {

// ---------------- 全局配置 / 帧号 ----------------

std::mutex &scratchConfigMutex() noexcept {
    static std::mutex Mutex;
    return Mutex;
}

ScratchAllocatorConfig &scratchGlobalConfig() noexcept {
    static ScratchAllocatorConfig Config;
    return Config;
}

std::atomic<bool> &scratchConfigClosed() noexcept {
    static std::atomic<bool> Closed{false};
    return Closed;
}

std::atomic<uint32_t> &scratchFrameId() noexcept {
    static std::atomic<uint32_t> FrameId{0};
    return FrameId;
}

size_t scratchPageSize() noexcept {
    static const size_t PageSize = AllocatorFacade::getPageSize();
    return PageSize;
}

// 首次使用的一次性准备(关闭配置 + 缓存页大小). 函数内静态初始化保证线程安全.
void scratchEnsureReady() noexcept {
    static const bool Ready = [] {
        scratchConfigClosed().store(true, std::memory_order_release);
        (void)scratchPageSize(); // 缓存页大小(触发引擎惰性初始化)
        return true;
    }();
    (void)Ready;
}

// ---------------- 指针 / 辅助 ----------------

std::byte *scratchAlignPtr(std::byte *Ptr, const size_t Alignment) noexcept {
    return reinterpret_cast<std::byte *>(alignup(reinterpret_cast<uintptr_t>(Ptr), Alignment));
}

size_t scratchCountSlabs(const ScratchSlab *Head) noexcept {
    size_t Count = 0;
    while (Head) {
        ++Count;
        Head = Head->Next;
    }
    return Count;
}

void scratchRecomputeUsedBytes(ScratchFrame &Frame) noexcept {
    size_t Used = 0;
    for (const ScratchSlab *Slab = Frame.SlabsHead; Slab; Slab = Slab->Next) {
        Used += static_cast<size_t>(Slab->Bump - Slab->Base);
    }
    Frame.UsedBytes = Used;
}

// ---------------- slab 对象池(空闲池, 跨帧复用) ----------------

ScratchSlab *scratchAllocSlabObject() noexcept {
    void *Memory = mem::BootstrapArena::self().allocate(sizeof(ScratchSlab), alignof(ScratchSlab));
    if (!Memory) {
        return nullptr;
    }
    return new (Memory) ScratchSlab{};
}

ScratchSlab *scratchPopFreeSlab(ScratchThreadState &State) noexcept {
    ScratchSlab *Slab = State.FreeSlabs;
    if (!Slab) {
        return nullptr;
    }
    State.FreeSlabs = Slab->PoolNext;
    Slab->PoolNext = nullptr;
    --State.FreeSlabCount;
    if (Slab->Backing.isValid()) {
        State.RetainedSlabBytes -= Slab->Capacity;
    }
    return Slab;
}

void scratchPushFreeSlab(ScratchThreadState &State, ScratchSlab *Slab) noexcept {
    Slab->PoolNext = State.FreeSlabs;
    State.FreeSlabs = Slab;
    ++State.FreeSlabCount;
    if (Slab->Backing.isValid()) {
        State.RetainedSlabBytes += Slab->Capacity;
    }
}

// 帧回收: 归还 slab 到空闲池(超预算则释放 backing 成"空壳").
void scratchRetireSlab(ScratchThreadState &State, ScratchSlab *Slab) noexcept {
    if (Slab->Backing.isValid() &&
        State.RetainedSlabBytes + Slab->Capacity > scratchGlobalConfig().MaxRetainedSlabBytes) {
        AllocatorFacade::releasePages(Slab->Backing);
        Slab->Backing = {};
        Slab->Base = nullptr;
        Slab->Capacity = 0;
        Slab->End = nullptr;
    }

    Slab->Bump = Slab->Base;
    if (Slab->Base) {
        Slab->End = Slab->Base + Slab->Capacity;
    }
    Slab->Next = nullptr;
    scratchPushFreeSlab(State, Slab);
}

// ---------------- 增长 / 溢出 ----------------

bool scratchGrowSlab(ScratchThreadState &State, ScratchFrame &Frame,
                     const size_t Size, const size_t Alignment) {
    // B9 修复: NeedBytes = Size + (Alignment-1) 溢出防护(对抗性 MaxBumpAllocation 配置).
    if (Size > (std::numeric_limits<size_t>::max)() - (Alignment - 1)) {
        return false;
    }
    const size_t NeedBytes = Size + (Alignment - 1); // 最坏 padding
    const size_t SlabBytes = std::max(scratchGlobalConfig().SlabBytes, NeedBytes);
    const size_t PageSize  = scratchPageSize();
    if (SlabBytes > (std::numeric_limits<size_t>::max)() - (PageSize - 1)) {
        return false;
    }
    const size_t PageCount = (SlabBytes + PageSize - 1) / PageSize;

    ScratchSlab *Slab = scratchPopFreeSlab(State);
    if (!Slab) {
        Slab = scratchAllocSlabObject();
        if (!Slab) {
            return false;
        }
    }

    // 保留的 backing 过小则释放后重新获取
    if (Slab->Backing.isValid() && Slab->Capacity < SlabBytes) {
        AllocatorFacade::releasePages(Slab->Backing);
        Slab->Backing = {};
        Slab->Base = nullptr;
        Slab->Capacity = 0;
    }

    if (!Slab->Backing.isValid()) {
        PageSpan Span = AllocatorFacade::acquirePages(PageCount);
        if (!Span.isValid()) {
            scratchPushFreeSlab(State, Slab); // 空壳放回池
            return false;
        }
        Slab->Base = Span.Base;
        Slab->Capacity = Span.getBytes();
        Slab->Backing = Span;
    }

    Slab->End = Slab->Base + Slab->Capacity;
    Slab->Bump = Slab->Base;
    Slab->Next = nullptr;

    if (Frame.SlabsTail) {
        Frame.SlabsTail->Next = Slab;
    } else {
        Frame.SlabsHead = Slab;
    }
    Frame.SlabsTail = Slab;
    return true;
}

void scratchReleaseOverflowBlock(ScratchOverflowBlock *Block) noexcept {
    AllocatorFacade::deallocateTransient(
        Block, Block->UserOffset + Block->Size, Block->Alignment, ScratchResourceId);
}

void *scratchAllocateOverflow(ScratchFrame &Frame, const size_t Size, const size_t Alignment) {
    // 实际对齐至少满足 ScratchOverflowBlock 自身对齐, 避免块首结构被放在非对齐地址.
    const size_t Effective = std::max(Alignment, alignof(ScratchOverflowBlock));
    const size_t Header = alignup(sizeof(ScratchOverflowBlock), Effective);
    if (Size > (std::numeric_limits<size_t>::max)() - Header) [[unlikely]] {
        throwBadAllocException();
    }
    const size_t Total = Header + Size;

    void *Raw = AllocatorFacade::allocateTransient(
        Total, Effective, ScratchResourceId, /*IsZeroMemory=*/false, /*IsNoThrow=*/false);

    auto *Block = new (Raw) ScratchOverflowBlock{};
    Block->Next       = Frame.OverflowHead;
    Block->Size       = Size;
    Block->Alignment  = Effective;
    Block->UserOffset = Header;
    Block->FrameIndex = scratchFrameId().load(std::memory_order_relaxed);

    Frame.OverflowHead = Block;
    if (!Frame.OverflowTail) {
        Frame.OverflowTail = Block;
    }
    ++Frame.OverflowCount;
    Frame.OverflowBytes += Size;

    return reinterpret_cast<std::byte *>(Raw) + Header;
}

} // namespace

// ---------------- 门面实现 ----------------

bool ScratchAllocator::configure(const ScratchAllocatorConfig &Config) {
    std::lock_guard Lock(scratchConfigMutex());
    if (scratchConfigClosed().load(std::memory_order_acquire)) {
        return false;
    }
    if (Config.SlabBytes == 0 || Config.MaxBumpAllocation == 0) {
        return false;
    }
    scratchGlobalConfig() = Config;
    return true;
}

const ScratchAllocatorConfig &ScratchAllocator::getConfig() noexcept {
    return scratchGlobalConfig();
}

void ScratchAllocator::setCurrentFrame(const uint32_t Frame) noexcept {
    scratchEnsureReady();
    scratchFrameId().store(Frame, std::memory_order_relaxed);
}

uint32_t ScratchAllocator::getCurrentFrame() noexcept {
    return scratchFrameId().load(std::memory_order_relaxed);
}

void ScratchAllocator::swap() noexcept {
    scratchEnsureReady();
    ScratchThreadState &State = mem::scratchTls();
    State.Active = static_cast<uint8_t>(1 - State.Active);
    State.Dirty = false;
}

void ScratchAllocator::beginFrame(const uint32_t Frame) noexcept {
    swap();
    setCurrentFrame(Frame);
}

void ScratchAllocator::reset() noexcept {
    ScratchThreadState &State = mem::scratchTls();
    ScratchFrame &Frame = State.Frames[1 - State.Active];

    ScratchSlab *Slab = Frame.SlabsHead;
    while (Slab) {
        ScratchSlab *Next = Slab->Next;
        scratchRetireSlab(State, Slab);
        Slab = Next;
    }
    Frame.SlabsHead = Frame.SlabsTail = nullptr;

    ScratchOverflowBlock *Overflow = Frame.OverflowHead;
    while (Overflow) {
        ScratchOverflowBlock *Next = Overflow->Next;
        --Frame.OverflowCount;
        Frame.OverflowBytes -= Overflow->Size;
        scratchReleaseOverflowBlock(Overflow);
        Overflow = Next;
    }
    Frame.OverflowHead = Frame.OverflowTail = nullptr;
    Frame.UsedBytes = 0;
    Frame.PeakBytes = 0;
    Frame.OverflowCount = 0;
    Frame.OverflowBytes = 0;
}

void *ScratchAllocator::allocate(const size_t Size, const size_t Alignment) {
    scratchEnsureReady();

    if (Size == 0) {
        throwBadAllocException();
    }
    if (!isPowerOfTwo(Alignment) || Alignment > ::MaxSupportedAlignment) {
        throwBadAllocException();
    }

    ScratchThreadState &State = mem::scratchTls();
    const ScratchAllocatorConfig &Config = getConfig();

    ScratchFrame &Frame = State.Frames[State.Active];

    // 大块 / 超页对齐 → 溢出到通用堆并打 tag
    if (Size > Config.MaxBumpAllocation || Alignment > scratchPageSize()) {
        // B7 修复: 溢出路径也置 Dirty, 否则纯溢出帧被误报为"干净".
        State.Dirty = true;
        return scratchAllocateOverflow(Frame, Size, Alignment);
    }

    // B8/B10 修复: 用整数地址运算对齐并校验容量, 避免 scratchAlignPtr 把指针
    // 推到 slab 末尾之外(Ptr+Size 越界 UB); UsedBytes 按实际 bump 消耗(含 padding)
    // 记账, 与 release(mark) 的 scratchRecomputeUsedBytes 口径一致.
    ScratchSlab *Cur      = Frame.SlabsTail;
    std::byte   *Aligned  = nullptr;
    size_t       Consumed = 0;
    if (Cur) {
        const uintptr_t BumpAddr = reinterpret_cast<uintptr_t>(Cur->Bump);
        const uintptr_t A        = alignup(BumpAddr, Alignment);
        const uintptr_t EndAddr  = reinterpret_cast<uintptr_t>(Cur->End);
        if (A >= BumpAddr && A <= EndAddr && Size <= EndAddr - A) {
            Aligned  = reinterpret_cast<std::byte *>(A);
            Consumed = static_cast<size_t>(A - BumpAddr) + Size;
        }
    }
    if (!Aligned) {
        if (!scratchGrowSlab(State, Frame, Size, Alignment)) {
            throwBadAllocException();
        }
        Cur = Frame.SlabsTail;
        const uintptr_t BumpAddr = reinterpret_cast<uintptr_t>(Cur->Bump);
        const uintptr_t A        = alignup(BumpAddr, Alignment);
        Aligned  = reinterpret_cast<std::byte *>(A);
        Consumed = static_cast<size_t>(A - BumpAddr) + Size;
    }

    Cur->Bump = Aligned + Size;
    Frame.UsedBytes += Consumed;
    if (Frame.UsedBytes > Frame.PeakBytes) {
        Frame.PeakBytes = Frame.UsedBytes;
    }
    State.Dirty = true;
    return Aligned;
}

void *ScratchAllocator::allocateZeroed(const size_t Size, const size_t Alignment) {
    void *Ptr = allocate(Size, Alignment);
    std::memset(Ptr, 0, Size);
    return Ptr;
}

ScratchAllocator::Mark ScratchAllocator::mark() noexcept {
    scratchEnsureReady();
    ScratchThreadState &State = mem::scratchTls();
    ScratchFrame &Frame = State.Frames[State.Active];

    Mark Result;
    Result.Slab         = Frame.SlabsTail;
    Result.Offset       = Frame.SlabsTail ? static_cast<void *>(Frame.SlabsTail->Bump) : nullptr;
    Result.OverflowHead = Frame.OverflowHead;
    Result.FrameId      = scratchFrameId().load(std::memory_order_relaxed);
    Result.Active       = State.Active;
    return Result;
}

void ScratchAllocator::release(const Mark &MarkHandle) noexcept {
    ScratchThreadState &State = mem::scratchTls();
    const uint32_t Frame = scratchFrameId().load(std::memory_order_relaxed);

    if (MarkHandle.FrameId != Frame || MarkHandle.Active != State.Active) {
        assert(false && "ScratchAllocator::release: stale mark (frame or active-buffer mismatch)");
        return;
    }

    ScratchFrame &ActiveFrame = State.Frames[State.Active];
    auto *MarkSlab = static_cast<ScratchSlab *>(MarkHandle.Slab);

    if (!MarkSlab) {
        ScratchSlab *Cur = ActiveFrame.SlabsHead;
        while (Cur) {
            ScratchSlab *Next = Cur->Next;
            scratchRetireSlab(State, Cur);
            Cur = Next;
        }
        ActiveFrame.SlabsHead = ActiveFrame.SlabsTail = nullptr;
    } else {
        ScratchSlab *Suffix = MarkSlab->Next;
        MarkSlab->Next = nullptr;
        MarkSlab->Bump = static_cast<std::byte *>(MarkHandle.Offset);
        ActiveFrame.SlabsTail = MarkSlab;
        while (Suffix) {
            ScratchSlab *Next = Suffix->Next;
            scratchRetireSlab(State, Suffix);
            Suffix = Next;
        }
    }

    auto *MarkOverflow = static_cast<ScratchOverflowBlock *>(MarkHandle.OverflowHead);
    while (ActiveFrame.OverflowHead != MarkOverflow) {
        ScratchOverflowBlock *Head = ActiveFrame.OverflowHead;
        ActiveFrame.OverflowHead = Head->Next;
        --ActiveFrame.OverflowCount;
        ActiveFrame.OverflowBytes -= Head->Size;
        scratchReleaseOverflowBlock(Head);
    }
    if (!ActiveFrame.OverflowHead) {
        ActiveFrame.OverflowTail = nullptr;
    }

    scratchRecomputeUsedBytes(ActiveFrame);
}

void ScratchAllocator::onThreadExit() noexcept {
    ScratchThreadState &State = mem::scratchTls();

    for (int Index = 0; Index < 2; ++Index) {
        ScratchFrame &Frame = State.Frames[Index];
        ScratchSlab *Slab = Frame.SlabsHead;
        while (Slab) {
            ScratchSlab *Next = Slab->Next;
            if (Slab->Backing.isValid()) {
                AllocatorFacade::releasePages(Slab->Backing);
            }
            Slab->Backing = {};
            Slab = Next;
        }
        Frame.SlabsHead = Frame.SlabsTail = nullptr;

        ScratchOverflowBlock *Overflow = Frame.OverflowHead;
        while (Overflow) {
            ScratchOverflowBlock *Next = Overflow->Next;
            scratchReleaseOverflowBlock(Overflow);
            Overflow = Next;
        }
        Frame.OverflowHead = Frame.OverflowTail = nullptr;
        Frame.UsedBytes = Frame.PeakBytes = 0;
        Frame.OverflowCount = Frame.OverflowBytes = 0;
    }

    ScratchSlab *Free = State.FreeSlabs;
    while (Free) {
        ScratchSlab *Next = Free->PoolNext;
        if (Free->Backing.isValid()) {
            AllocatorFacade::releasePages(Free->Backing);
        }
        Free->Backing = {};
        Free = Next;
    }
    State.FreeSlabs = nullptr;
    State.FreeSlabCount = 0;
    State.RetainedSlabBytes = 0;
    State.Active = 0;
    State.Dirty = false;
}

ScratchStats ScratchAllocator::getStats() noexcept {
    ScratchThreadState &State = mem::scratchTls();
    const ScratchFrame &Frame = State.Frames[State.Active];

    ScratchStats Stats;
    Stats.ActiveUsedBytes     = Frame.UsedBytes;
    Stats.ActivePeakBytes     = Frame.PeakBytes;
    Stats.ActiveSlabCount     = scratchCountSlabs(Frame.SlabsHead);
    Stats.ActiveOverflowCount = Frame.OverflowCount;
    Stats.ActiveOverflowBytes = Frame.OverflowBytes;
    Stats.RetainedSlabCount   = State.FreeSlabCount;
    Stats.RetainedSlabBytes   = State.RetainedSlabBytes;
    Stats.CurrentFrame        = scratchFrameId().load(std::memory_order_relaxed);
    Stats.Active              = State.Active;
    Stats.Dirty               = State.Dirty;
    return Stats;
}

} // namespace infra
