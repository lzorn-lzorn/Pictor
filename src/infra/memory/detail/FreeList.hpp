//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_FREELIST_HPP
#define PICTOR_FREELIST_HPP

#include <cstddef>
#include <cstdint>

#include <infra/memory/detail/MemSpan.hpp>

namespace infra::impl{

/**
 * @brief 空闲块内嵌 next 指针的混淆(H2, 编译开关 INFRA_MEM_ENABLE_POINTER_ENCODING).
 * @note 编码 = Value ^ (Salt ^ mix(Slot 地址)), XOR 对合: 同一函数即编码即解码.
 *       使 freelist 元数据不再是明文指针; 块被越界写/use-after-free 写坏后,
 *       pop 侧解码出非法地址, 由归属校验(probeBlock)/断言立即截获, 而非把
 *       freelist 导向任意地址. 关闭开关时为恒等(零开销).
 */
[[nodiscard]] inline void* obfuscateBlockLink(const void* Slot, const void* Value) noexcept {
    if constexpr (MemoryCompileEnablePointerEncoding) {
        return reinterpret_cast<void*>(
            reinterpret_cast<uintptr_t>(Value) ^ SecurityContext::instance().linkMix(Slot));
    }
    return const_cast<void*>(static_cast<const void*>(Value));
}

/**
 * @brief 无计数的侵入式单链表(栈)。只负责 next 指针的链接与弹出，
 *        不维护元素个数；计数/预算策略由派生类(FreeList)或使用方(DeferredFreeList)负责。
 * @note 节点指针复用块首 8 字节，无额外内存开销；所有操作均为栈式 O(1)/O(MaxCount)。
 */
class IntrusiveBlockStack {
public:
    /**
     * @brief 将一个块压入栈顶。
     * @param Block 块指针，其首 8 字节会被改写为 next 指针
     */
    void push(void* Block) noexcept;

    /**
     * @brief 弹出栈顶块。
     * @return 块指针；栈为空时返回 nullptr
     */
    void *pop() noexcept;

    /**
     * @brief 将一条已串联的块链压入栈顶。
     * @param BatchHead 批链头
     * @param BatchTail 批链尾
     */
    void pushBatch(void* BatchHead, void* BatchTail) noexcept;

    /**
     * @brief 弹出至多 MaxCount 个节点。
     * @param MaxCount 最大节点数
     * @param OutHead  输出批链头；栈为空时置 nullptr
     * @param OutTail  输出批链尾(其 next 已被置 nullptr)；栈为空时置 nullptr
     * @return 实际弹出的节点数
     */
    [[nodiscard]] uint16_t popBatch(uint16_t MaxCount, void*& OutHead, void*& OutTail) noexcept;

    [[nodiscard]] bool isEmpty() const noexcept {
        return Head == nullptr;
    }

    [[nodiscard]] void *getHead() const noexcept {
        return Head;
    }

    void clear() noexcept {
        Head = nullptr;
    }

protected:
    void* Head = nullptr;
};

/**
 * @brief 线程私有侵入式单链表，作为 ThreadCache 每个 size class 的空闲块列表。
 * @note 节点指针复用块首 8 字节，无额外内存开销；Count/MaxCount 用于预算控制。
 */
class FreeList : public IntrusiveBlockStack {
public:
    /**
     * @brief 将一个块压入链表头。
     * @param Block 块指针，其首 8 字节会被改写为 next 指针
     */
    void push(void* Block) noexcept;

    /**
     * @brief 弹出链表头块。
     * @return 块指针；链表为空时返回 nullptr
     */
    void *pop() noexcept;

    /**
     * @brief 将一条已串联的块链压入链表头。
     * @param BatchHead  批链头
     * @param BatchTail  批链尾
     * @param BatchCount 批块数
     */
    void pushBatch(void* BatchHead, void* BatchTail, uint16_t BatchCount) noexcept;

    /**
     * @brief 弹出至多 RequestCount 个块的批链。
     * @param RequestCount 最大块数
     * @param Tail     输出批链尾
     * @return 批链头；链表为空时返回 nullptr
     */
    void *popBatch(uint16_t RequestCount, void*&Tail) noexcept;

    [[nodiscard]] size_t getCount() const noexcept {
        return Count;
    }

    [[nodiscard]] uint16_t getMaxCount() const noexcept {
        return MaxCount;
    }

    void setMaxCount(const uint16_t Value) noexcept {
        MaxCount = Value;
    }

    void clear() noexcept;

private:
    size_t   Count    = {0};
    uint16_t MaxCount = {0};
};

// 线程缓存次级溢出缓冲：与 FreeList 共用无计数的侵入式栈实现，
// 但不携带 Count/MaxCount(其预算按字节 DeferredBytes 计，见 ThreadCache)。
using DeferredFreeList = IntrusiveBlockStack;

}
#endif //PICTOR_FREELIST_HPP
