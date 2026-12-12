#include <infra/memory/detail/FreeList.hpp>

namespace infra::impl{

void IntrusiveBlockStack::push(void* Block) noexcept {
    if (!Block) [[unlikely]] {
        return;
    }

    *reinterpret_cast<void **>(Block) = obfuscateBlockLink(Block, Head);
    Head                              = Block;
}

void *IntrusiveBlockStack::pop() noexcept {
    if (!Head) [[unlikely]] {
        return nullptr;
    }

    // @note: load-load 依赖: 后一条 load 的地址依赖于前一条 load 的数据
    // 其生成:
    // mov rax, QWORD PTR [rdi]   ; load 1: 读 Head
    // mov rdx, QWORD PTR [rax]   ; load 2: 读 *Block
    // 换句话说 load Head -> 得到 Block 地址 -> load *Block -> 得到 next
    void* Block = Head;
    void* Next  = obfuscateBlockLink(Block, *reinterpret_cast<void **>(Block));
    Head        = Next; // load-load 依赖

    // 预取 Next 的 cache line，让下一次 pop 的 *Next load 命中
    if (Next) [[likely]] {
        prefetchRead(Next);
    }
    return Block;
}

void IntrusiveBlockStack::pushBatch(void* BatchHead, void* BatchTail) noexcept {
    if (!BatchHead || !BatchTail) {
        return;
    }

    *reinterpret_cast<void **>(BatchTail) = obfuscateBlockLink(BatchTail, Head);
    Head                                  = BatchHead;
}

uint16_t IntrusiveBlockStack::popBatch(uint16_t MaxCount, void*& OutHead, void*& OutTail) noexcept {
    OutHead = nullptr;
    OutTail = nullptr;
    if (!Head || MaxCount == 0) [[unlikely]] {
        return 0;
    }

    void*    BatchHead = Head;
    void*    Current   = BatchHead;
    uint16_t Popped    = 0;
    while (Current && Popped < MaxCount) {
        OutTail = Current;
        Current = obfuscateBlockLink(Current, *reinterpret_cast<void **>(Current));
        ++Popped;
    }
    *reinterpret_cast<void **>(OutTail) = obfuscateBlockLink(OutTail, nullptr);
    Head                                = Current;
    OutHead                             = BatchHead;
    return Popped;
}

void FreeList::push(void* Block) noexcept {
    if (!Block) [[unlikely]] {
        return;
    }

    IntrusiveBlockStack::push(Block);
    ++Count;
}

void *FreeList::pop() noexcept {
    void* Block = IntrusiveBlockStack::pop();
    if (Block) {
        --Count;
    }
    return Block;
}

void FreeList::pushBatch(void* BatchHead, void* BatchTail, uint16_t BatchCount) noexcept {
    if (!BatchHead || !BatchTail || BatchCount == 0) {
        return;
    }

    IntrusiveBlockStack::pushBatch(BatchHead, BatchTail);
    Count += BatchCount;
}

void *FreeList::popBatch(uint16_t RequestCount, void*&Tail) noexcept {
    void*        BatchHead = nullptr;
    const uint16_t Popped  = IntrusiveBlockStack::popBatch(RequestCount, BatchHead, Tail);
    Count                 -= Popped;
    return BatchHead;
}

void FreeList::clear() noexcept {
    IntrusiveBlockStack::clear();
    Count = 0;
}

}
