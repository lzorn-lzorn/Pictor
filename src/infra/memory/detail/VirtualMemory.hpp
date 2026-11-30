#ifndef PICTOR_VIRTUALMEMORY_HPP
#define PICTOR_VIRTUALMEMORY_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <infra/memory/detail/MemoryVisibility.hpp>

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

namespace infra::mem
{

/**
 * @note: 虚拟地址空间, PageAllocator 在其基础上进行分配, 并从中切片出若干个 PageSpan
 * 默认值 SmallRegionReserveBytes = 64MB
 */
struct VirtualRegion
{
    std::byte *Base      = nullptr; // 区间起始地址
    size_t ReservedSize  = 0;       // 已 reserve 的总大小
    // @note: 同一 region 的 commit/decommit 可能由多个线程并发执行
    //        (PageAllocator 在锁外提交不同 span), 因此用原子维护提交水位,
    //        消除 releaseSpan 反查/decommit 路径上的数据竞争.
    std::atomic<size_t> CommittedSize{0};
    size_t PageSize      = 0;       // 该区间使用的页大小
    int32_t NumaNode     = -1;      // NUMA 偏好
    bool HugePage        = false;   // 是否使用大页

    VirtualRegion() = default;

    VirtualRegion(const VirtualRegion &Other) noexcept {
        copyFrom(Other);
    }

    VirtualRegion &operator=(const VirtualRegion &Other) noexcept {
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
    std::byte *Base             = nullptr;
    size_t PageCount            = 0;
    size_t PageSize             = 0;
    void *OwnerRegion           = nullptr;
    std::uint64_t OwnerRegionId = 0;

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
    [[nodiscard]] static size_t getSystemPageSize() noexcept;
    [[nodiscard]] static size_t getHugePageSize() noexcept;

    /**
     * @brief 绑定事件总线：reserve/commit/decommit/release 成功时广播对应事件。
     * @note 仅广播慢路径（syscall）事件；无 observer 时 emit 自行短路。
     *       引擎在 MemoryAllocatorEngine 构造时绑定一次。
     * @return
     *     - void
     */
    static void bindEventBus(const MemoryEventBus *Bus) noexcept;

    /**
     * @brief 向操作系统提出内存申请, 但是 OS 不会真的分配内存, 只是标记虚拟内存地址
     * @param RequestedBytes 申请的内存大小
     * @param IsHugePage 是否申请大页面
     * @param NumaNode NumaNode 相关设置, 负数则使用默认配置
     * @return 失败则返回一个空的 VirtualRegion
     */
    [[nodiscard]] static VirtualRegion reserve(size_t RequestedBytes, bool IsHugePage, int32_t NumaNode = -1) noexcept;

    /**
     * @brief 一次性保留并提交一段地址空间(1 次 syscall, 非大页时).
     * @param RequestedBytes 申请的内存大小
     * @param IsHugePage 是否申请大页面
     * @param NumaNode NUMA 节点偏好, 负数表示默认
     * @note 大页无法一次性提交时回退为 reserve + commit 两步.
     * @return 失败返回空 VirtualRegion.
     */
    [[nodiscard]] static VirtualRegion reserveAndCommit(size_t RequestedBytes, bool IsHugePage, int32_t NumaNode = -1) noexcept;

    /**
     * @brief 向操作系统申请实际物理内存
     * @param Region
     * @param Offset Region Base 开始的偏移量
     * @param Bytes Commit 的实际上 Size
     * @return
     */
    static bool commit(VirtualRegion& Region, size_t Offset, size_t Bytes) noexcept;

    /**
     * @brief 撤回 commit, 即让操作系统收回物理页面, 但是地址空间依旧保留
     * @param Region
     * @param Offset
     * @param Bytes
     * @return
     */
    static bool decommit(VirtualRegion& Region, size_t Offset, size_t Bytes) noexcept;

    /**
     * @brief 释放虚拟地址空间,
     * @param Region
     */
    static void release(VirtualRegion& Region) noexcept;

private:
#if defined(_WIN32)
    [[nodiscard]] static void* allocateWindows(
        void* Hint,
        const size_t Size,
        const DWORD AllocType,
        const DWORD Protect,
        const std::int32_t NumaNode) noexcept;
#endif
    static void emitBackendEvent(MemoryEventType Type, void *Base, std::size_t Bytes) noexcept;
    static std::atomic<const MemoryEventBus *> EventSink;
};

}

#endif //PICTOR_VIRTUALMEMORY_HPP
