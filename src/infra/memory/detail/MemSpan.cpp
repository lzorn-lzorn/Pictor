
#include <infra/memory/detail/MemSpan.hpp>

#include <infra/memory/detail/FreeList.hpp>

#include <cassert>

namespace pictor::infra::impl
{

void MemSpan::reset() noexcept
{
    Next     = nullptr;
    Prev     = nullptr;
    PoolNext = nullptr;

    BlockSize        = 0;
    TotalBlocks      = 0;
    FreeBlocks       = 0;
    SizeClassIndex   = InvalidSizeClass;
    BucketShardIndex = 0;
    StateFlags       = 0;
    setReleased(false);

    FreeList    = nullptr;
    SpanBase    = nullptr;
    BackingSpan = {};
}

void MemSpan::setup(
    uint32_t        InBlockSize,
    uint16_t        InTotalBlocks,
    uint16_t        InSizeClassIndex,
    uint16_t        InBucketShardIndex,
    std::byte *     InSpanBase,
    const PageSpan &InBackingSpan) noexcept {
    BlockSize        = InBlockSize;
    TotalBlocks      = InTotalBlocks;
    FreeBlocks       = InTotalBlocks;
    SizeClassIndex   = InSizeClassIndex;
    BucketShardIndex = InBucketShardIndex;
    SpanBase         = InSpanBase;
    BackingSpan      = InBackingSpan;
    StateFlags       = 0;
    setReleased(false);

    if (InTotalBlocks == 0) [[unlikely]] {
        FreeList = nullptr;
        return;
    }

    std::byte* Block     = InSpanBase;
    std::byte* NextBlock = Block + InBlockSize;
    for (std::uint16_t I = 1; I < InTotalBlocks; ++I) {
        *reinterpret_cast<void **>(Block) = obfuscateBlockLink(Block, NextBlock);
        prefetchWrite(NextBlock);
        Block     = NextBlock;
        NextBlock = Block + InBlockSize;
    }
    *reinterpret_cast<void **>(Block) = obfuscateBlockLink(Block, nullptr);
    FreeList                          = InSpanBase;
}

void *MemSpan::popBlock() noexcept {
    if (!FreeList) [[unlikely]] {
        return nullptr;
    }

    void* Block     = FreeList;
    void* NextBlock = obfuscateBlockLink(Block, *reinterpret_cast<void **>(Block));
    FreeList        = NextBlock;
    --FreeBlocks;

    if (NextBlock) [[likely]] {
        const void* NextNext = obfuscateBlockLink(
            NextBlock, *reinterpret_cast<const void * const*>(NextBlock));
        prefetchRead(NextNext);
    }
    return Block;
}

void *MemSpan::popBatch(std::uint16_t MaxCount, void*&Tail) noexcept {
    Tail = nullptr;
    if (!FreeList || MaxCount == 0) [[unlikely]] {
        return nullptr;
    }

    void*         BatchHead = FreeList;
    void*         PrevTmp   = BatchHead;
    void*         Current   = obfuscateBlockLink(BatchHead, *reinterpret_cast<void **>(BatchHead));
    std::uint16_t Popped    = 1;

    // 带预取的批量遍历
    while (Current && Popped < MaxCount) {
        const void* NextNext = obfuscateBlockLink(
            Current, *reinterpret_cast<const void * const*>(Current));
        prefetchRead(NextNext);

        PrevTmp = Current;
        Current = const_cast<void *>(NextNext);
        ++Popped;
    }

    *reinterpret_cast<void **>(PrevTmp) = obfuscateBlockLink(PrevTmp, nullptr);
    Tail                                = PrevTmp;
    FreeList                            = Current;
    FreeBlocks                          = static_cast<std::uint16_t>(FreeBlocks - Popped);
    return BatchHead;
}


void MemSpan::pushBlock(void* Block) noexcept {
    if (!Block) [[unlikely]] {
        return;
    }

    // C6 修复: Release 下溢出(双重释放/外来块)直接丢弃, 保持 FreeBlocks 与
    // 链表长度一致 —— 旧实现的饱和加法会让计数与链表失配, 后续 isFull/
    // isEmpty 失真; Debug 构建由 assert 快速失败.
    if (FreeBlocks >= TotalBlocks) {
        assert(false && "MemSpan::pushBlock: double free or foreign block");
        return;
    }

    *reinterpret_cast<void **>(Block) = obfuscateBlockLink(Block, FreeList);
    FreeList                          = Block;
    ++FreeBlocks;
}

void MemSpan::pushBatch(void* BatchHead, void* BatchTail, uint32_t BatchCount) noexcept {
    if (!BatchHead || !BatchTail || BatchCount == 0) {
        return;
    }

    // C6 修复: 同 pushBlock, 批量归还越界时整批丢弃, 不污染 freelist.
    if (BatchCount > static_cast<uint32_t>(TotalBlocks - FreeBlocks)) {
        assert(BatchCount <= static_cast<uint32_t>(TotalBlocks - FreeBlocks) &&
               "MemSpan::pushBatch: double free or foreign block");
        return;
    }

    *reinterpret_cast<void **>(BatchTail) = obfuscateBlockLink(BatchTail, FreeList);
    FreeList                              = BatchHead;
    FreeBlocks                            = static_cast<uint16_t>(FreeBlocks + BatchCount);
}

void MemSpan::setPartial(bool Value) noexcept {
    StateFlags = Value ? static_cast<std::uint8_t>(StateFlags | StatePartial)
                     : static_cast<std::uint8_t>(StateFlags & ~StatePartial);
}
void MemSpan::setEmpty(bool Value) noexcept {
    StateFlags = Value ? static_cast<std::uint8_t>(StateFlags | StateEmpty)
                     : static_cast<std::uint8_t>(StateFlags & ~StateEmpty);
}
void MemSpan::setReleased(bool Value) noexcept {
    Released.store(Value, std::memory_order_release);
}
}