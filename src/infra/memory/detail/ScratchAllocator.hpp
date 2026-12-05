//
// ScratchAllocator.hpp — 帧分配器内部结构(detail).
//
// 本头文件仅被 ScratchAllocator.cpp 包含; 对外公开入口见
// infra/memory/ScratchAllocator.hpp (pictor::infra::ScratchAllocator).
//

#ifndef PICTOR_SCRATCHALLOCATOR_DETAIL_HPP
#define PICTOR_SCRATCHALLOCATOR_DETAIL_HPP

#include <cstddef>
#include <cstdint>

#include <infra/memory/detail/VirtualMemory.hpp>

namespace pictor::infra::impl{

/** @brief 溢出块 tag 魔数(防御/诊断). */
inline constexpr uint16_t ScratchOverflowMagic = 0x5CA7; // "SCAT"

/**
 * @brief 溢出块: 超过 bump 上限的大块走通用堆, 块首带侵入式 tag 头.
 * @note Next 复用块首; 用户数据从 UserOffset 处开始(按 Alignment 对齐).
 */
struct ScratchOverflowBlock {
    ScratchOverflowBlock *Next       = nullptr;
    size_t                Size       = 0; // 用户请求字节
    size_t                Alignment  = 0; // 实际申请对齐(≥ 用户对齐)
    size_t                UserOffset = 0; // 块首到用户数据偏移
    uint32_t              FrameIndex = 0;
    uint16_t              Magic      = ScratchOverflowMagic;
};

/**
 * @brief slab: 从 PageAllocator 取的一块连续页(页级大块), 帧内 bump 分配单元.
 */
struct ScratchSlab {
    ScratchSlab *Next     = nullptr; // 帧内 slab 链
    ScratchSlab *PoolNext = nullptr; // 空闲池链
    std::byte   *Base     = nullptr; // 可分配区起始
    std::byte   *Bump     = nullptr; // 当前 bump 位置
    std::byte   *End      = nullptr; // Base + Capacity
    size_t       Capacity = 0;
    PageSpan     Backing{};          // 归还 PageAllocator 用
};

/**
 * @brief 帧缓冲(A/B 之一): 一帧内的 slab 链 + 溢出链 + 记账.
 */
struct ScratchFrame {
    ScratchSlab          *SlabsHead     = nullptr;
    ScratchSlab          *SlabsTail     = nullptr;
    ScratchOverflowBlock *OverflowHead  = nullptr;
    ScratchOverflowBlock *OverflowTail  = nullptr;
    size_t                UsedBytes     = 0;
    size_t                PeakBytes     = 0;
    size_t                OverflowCount = 0;
    size_t                OverflowBytes = 0;
};

/**
 * @brief 每线程 TLS 状态: 双缓冲 + 空闲 slab 池.
 */
struct ScratchThreadState {
    ScratchFrame Frames[2];           // 帧 A / 帧 B
    uint8_t      Active = 0;          // 当前写入缓冲下标
    bool         Dirty  = false;      // 本帧是否已发生分配
    ScratchSlab *FreeSlabs        = nullptr;
    size_t       FreeSlabCount    = 0;
    size_t       RetainedSlabBytes = 0;
};

/** @brief 当前线程 TLS 状态(定义于 ScratchAllocator.cpp). */
[[nodiscard]] ScratchThreadState &scratchTls() noexcept;

} // namespace pictor::infra::impl

#endif //PICTOR_SCRATCHALLOCATOR_DETAIL_HPP
