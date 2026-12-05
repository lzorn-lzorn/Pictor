#ifndef PICTOR_VIRTUALMEMORY_HPP
#define PICTOR_VIRTUALMEMORY_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <infra/memory/detail/MemoryCommon.hpp>

#if defined(_WIN32)
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   include <Windows.h>
#else
#   include <sys/mman.h>
#   include <unistd.h>
#endif

namespace pictor::infra::impl
{

/**
 * @note: 虚拟地址空间, PageAllocator 在其基础上进行分配, 并从中切片出若干个 PageSpan
 * 默认值 SmallRegionReserveBytes = 64MB
 */
struct VirtualRegion
{
    std::byte*          Base          = nullptr; // 区间起始地址
    size_t              ReservedSize  = 0;       // 已 reserve 的总大小
    size_t              PageSize      = 0;     // 该区间使用的页大小
    std::atomic<size_t> CommittedSize = 0;
    int32_t             NumaNode      = -1;    // NUMA 偏好
    bool                HugePage      = false; // 是否使用大页

    VirtualRegion() = default;

    VirtualRegion(VirtualRegion const &Other) noexcept {
        copyFrom(Other);
    }

    VirtualRegion &operator=(VirtualRegion const &Other) noexcept {
        if (this != &Other) {
            copyFrom(Other);
        }
        return *this;
    }

    [[nodiscard]] bool isValid() const noexcept {
        return Base != nullptr;
    }

    void reset() noexcept;

private:
    void copyFrom(const VirtualRegion &Other) noexcept {
        Base         = Other.Base;
        ReservedSize = Other.ReservedSize;
        CommittedSize.store(Other.CommittedSize.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
        PageSize  = Other.PageSize;
        NumaNode  = Other.NumaNode;
        HugePage  = Other.HugePage;
    }
};

/**
 * @note: PageSpan 不拥有内存, 其仅是 (Regin*, 起始页, 页数) 三元组
 */
struct PageSpan
{
    std::byte* Base          = nullptr;
    size_t     PageCount     = 0;
    size_t     PageSize      = 0;
    void*      OwnerRegion   = nullptr;
    uint64_t   OwnerRegionId = 0;

    [[nodiscard]] bool isValid() const noexcept {
        return Base != nullptr && PageCount > 0 && PageSize > 0;
    }

    [[nodiscard]] size_t getBytes() const noexcept {
        return PageCount * PageSize;
    }
};

class VirtualMemory
{
public:
    struct OperationTotals {
        uint64_t Count;
        uint64_t Bytes;
    };
    struct Statistics {
        OperationTotals Reserve, Commit, Decommit, Release;
        uint64_t LiveReservedBytes;
        uint64_t DroppedEvents;
    };
    // @note 累计成功操作的范围（含重复提交），并发快照非事务性，不代表 RSS。
    [[nodiscard]] static Statistics getStatistics() noexcept;
    [[nodiscard]] static bool tryPopBackendEvent(MemoryEvent& Event) noexcept;
    [[nodiscard]] static size_t getSystemPageSize() noexcept;
    [[nodiscard]] static size_t getHugePageSize() noexcept;

    /**
    * @brief 非空参数开启有界事件采集；不保留总线指针，不同步调用观察者。
    * @note 消费方在分配器锁外拉取事件；队列满或竞争时丢弃并计数。
     */
    static void bindEventBus(const MemoryEventBus *Bus) noexcept;

    /**
     * @brief 向操作系统提出内存申请, 但是 OS 不会真的分配内存, 只是标记虚拟内存地址
     * @param RequestedBytes 申请的内存大小
    * @param IsHugePage 保留兼容参数；仅预留时使用普通页。
     * @param NumaNode NumaNode 相关设置, 负数则使用默认配置
     * @return 失败则返回一个空的 VirtualRegion
     */
    [[nodiscard]] static VirtualRegion reserve(size_t RequestedBytes, bool IsHugePage, int32_t NumaNode = -1) noexcept;

    /**
     * @brief 一次性保留并提交一段地址空间(1 次 syscall, 非大页时).
     * @param RequestedBytes 申请的内存大小
     * @param IsHugePage 是否申请大页面
     * @param NumaNode NUMA 节点偏好, 负数表示默认
    * @note 显式大页不可用时按普通页重新计算大小并回退。
     * @return 失败返回空 VirtualRegion.
     */
    [[nodiscard]] static VirtualRegion reserveAndCommit(size_t RequestedBytes, bool IsHugePage, int32_t NumaNode = -1) noexcept;

    /**
     * @brief 向操作系统申请实际物理内存
     * @param Region
    * @param Offset 页对齐的起始偏移量。
    * @param Bytes 非零长度，末尾向上取整；显式大页仅支持整块映射。
     * @return
     */
    static bool commit(VirtualRegion& Region, size_t Offset, size_t Bytes) noexcept;

    /**
     * @brief 撤回 commit, 即让操作系统收回物理页面, 但是地址空间依旧保留
     * @param Region
    * @param Offset 页对齐的起始偏移量。
    * @param Bytes 非零长度，末尾向上取整；显式大页不支持撤销提交。
     * @return
     */
    static bool decommit(VirtualRegion& Region, size_t Offset, size_t Bytes) noexcept;

    /**
     * @brief 释放虚拟地址空间,
     * @return true 表示释放成功; false 表示 OS 释放失败(地址空间仍保留,
     *         Region 未 reset, 调用方可保留句柄重试或延后处理, 避免永久泄漏).
     */
    static bool release(VirtualRegion& Region) noexcept;

private:
    static VirtualRegion map(size_t Bytes, bool Committed, bool Huge, int32_t Node) noexcept;
#if defined(_WIN32)
    [[nodiscard]] static void* allocateWindows(
        void* Hint,
        const size_t Size,
        const DWORD AllocType,
        const DWORD Protect,
        const std::int32_t NumaNode) noexcept;
#endif
    static void emitBackendEvent(MemoryEventType Type, void *Base, std::size_t Bytes) noexcept;
};

}

#endif //PICTOR_VIRTUALMEMORY_HPP
