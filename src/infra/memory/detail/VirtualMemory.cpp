#include "VirtualMemory.hpp"
#include "infra/common/Basic.hpp"
#include "infra/memory/detail/RadixTreeMap.hpp"

namespace infra::mem{

std::atomic<const MemoryEventBus *> VirtualMemory::EventSink{nullptr};

void VirtualRegion::reset() noexcept {
    Base          = nullptr;
    ReservedSize  = 0;
    CommittedSize.store(0, std::memory_order_relaxed);
    PageSize      = 0;
    NumaNode      = -1;
    HugePage      = false;
}


size_t VirtualMemory::getSystemPageSize() noexcept {
#if defined(_WIN32)
    SYSTEM_INFO Info{};
    ::GetSystemInfo(&Info);
    return static_cast<std::size_t>(Info.dwPageSize);
#else
    const long Value = ::sysconf(_SC_PAGESIZE);
    return Value > 0 ? static_cast<std::size_t>(Value) : 4096u;
#endif
}

size_t VirtualMemory::getHugePageSize() noexcept {
#if defined(_WIN32)
    const SIZE_T Value = ::GetLargePageMinimum();
    return Value == 0 ? 0u : static_cast<std::size_t>(Value);
#else
    return 2u * 1024u * 1024u;
#endif
}

void VirtualMemory::bindEventBus(const MemoryEventBus* Bus) noexcept {
    EventSink.store(Bus, std::memory_order_relaxed);
}

void VirtualMemory::emitBackendEvent(
    const MemoryEventType Type,
    void*                 Base,
    const std::size_t     Bytes) noexcept {
    // 无 observer 时短路，额外开销仅一次 relaxed load。
    const MemoryEventBus* Bus = EventSink.load(std::memory_order_relaxed);
    if (!Bus || !Bus->hasObservers()) {
        return;
    }

    MemoryEvent Event;
    Event.Type      = Type;
    Event.UserPtr   = Base;
    Event.Size      = Bytes;
    Event.Timestamp = getTimestampNs();
    Event.ThreadId  = std::this_thread::get_id();
    Bus->emit(Event);
}

VirtualRegion VirtualMemory::reserve(size_t RequestedBytes, bool IsHugePage, int32_t NumaNode) noexcept {
    const std::size_t systemPageSize  = getSystemPageSize();
    const std::size_t hugePageSize    = getHugePageSize();
    const bool requestHugePage        = IsHugePage && hugePageSize > 0;
    const std::size_t requestPageSize = requestHugePage ? hugePageSize : systemPageSize;
    const std::size_t AlignedBytes    = alignup(RequestedBytes, requestPageSize);
    if (AlignedBytes == 0) {
        return {};
    }

#if defined(_WIN32)
    std::byte *Base     = nullptr;
    bool HugePageMapped = false;

    if (requestHugePage) {
        constexpr DWORD hugeAllocType = MEM_RESERVE | MEM_LARGE_PAGES;
        Base                      = static_cast<std::byte *>(
            allocateWindows(nullptr, AlignedBytes, hugeAllocType, PAGE_READWRITE, NumaNode));
        HugePageMapped = Base != nullptr;
    }

    if (!Base) {
        Base = static_cast<std::byte *>(allocateWindows(nullptr, AlignedBytes, MEM_RESERVE, PAGE_READWRITE, NumaNode));
        HugePageMapped = false;
    }

    if (!Base) {
        return {};
    }

    VirtualRegion Region;
    Region.Base         = Base;
    Region.ReservedSize = AlignedBytes;
    Region.PageSize     = HugePageMapped ? hugePageSize : systemPageSize;
    Region.NumaNode     = NumaNode;
    Region.HugePage     = HugePageMapped;
    return Region;
#else
    int Flags             = MAP_PRIVATE | MAP_ANONYMOUS;
    bool HugePageMapped = false;
#   if defined(MAP_HUGETLB)
    if (requestHugePage) {
        Flags          |= MAP_HUGETLB;
        HugePageMapped = true;
    }
#   endif
    void *Base = ::mmap(nullptr, AlignedBytes, PROT_NONE, Flags, -1, 0);

#   if defined(MAP_HUGETLB)
    if (Base == MAP_FAILED && HugePageMapped) {
        Flags          &= ~MAP_HUGETLB;
        HugePageMapped = false;
        Base           = ::mmap(nullptr, AlignedBytes, PROT_NONE, Flags, -1, 0);
    }
#   endif

    if (Base == MAP_FAILED) {
        return {};
    }

    VirtualRegion Region;
    Region.Base         = static_cast<std::byte *>(Base);
    Region.ReservedSize = AlignedBytes;
    Region.PageSize     = HugePageMapped ? hugePageSize : systemPageSize;
    Region.NumaNode     = NumaNode;
    Region.HugePage     = HugePageMapped;
    return Region;
#endif
}

VirtualRegion VirtualMemory::reserveAndCommit(size_t RequestedBytes, bool IsHugePage, int32_t NumaNode) noexcept {
    const std::size_t systemPageSize  = getSystemPageSize();
    const std::size_t hugePageSize    = getHugePageSize();
    const bool requestHugePage        = IsHugePage && hugePageSize > 0;
    const std::size_t requestPageSize = requestHugePage ? hugePageSize : systemPageSize;
    const std::size_t AlignedBytes    = alignup(RequestedBytes, requestPageSize);
    if (AlignedBytes == 0) {
        return {};
    }

#if defined(_WIN32)
    if (!requestHugePage) {
        // 非大页: MEM_RESERVE | MEM_COMMIT 一次完成, 节省一次 syscall
        // (dedicated 大对象分配/释放热路径).
        std::byte* Base = static_cast<std::byte *>(allocateWindows(
            nullptr, AlignedBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, NumaNode));
        if (Base) {
            VirtualRegion Region;
            Region.Base         = Base;
            Region.ReservedSize = AlignedBytes;
            Region.PageSize     = systemPageSize;
            Region.NumaNode     = NumaNode;
            Region.HugePage     = false;
            Region.CommittedSize.store(AlignedBytes, std::memory_order_relaxed);
            return Region;
        }
    }
#else
    // POSIX: mmap 一次性映射可读写(按需提交), 天然一步完成.
    int Flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if (requestHugePage) {
#   if defined(MAP_HUGETLB)
        Flags |= MAP_HUGETLB;
#   endif
    }
    void* Base = ::mmap(nullptr, AlignedBytes, PROT_READ | PROT_WRITE, Flags, -1, 0);
    if (Base != MAP_FAILED) {
        VirtualRegion Region;
        Region.Base         = static_cast<std::byte *>(Base);
        Region.ReservedSize = AlignedBytes;
        Region.PageSize     = requestPageSize;
        Region.NumaNode     = NumaNode;
        Region.HugePage     = requestHugePage;
        Region.CommittedSize.store(AlignedBytes, std::memory_order_relaxed);
        return Region;
    }
#endif

    // 回退: 大页/失败路径按 reserve + commit 两步走.
    VirtualRegion Region = reserve(RequestedBytes, IsHugePage, NumaNode);
    if (Region.isValid()) {
        (void)commit(Region, 0, Region.ReservedSize);
    }
    return Region;
}

bool VirtualMemory::commit(VirtualRegion &Region, size_t Offset, size_t Bytes) noexcept {
    if (!Region.isValid()) {
        return false;
    }

    const std::size_t AlignedOffset = alignup(Offset, Region.PageSize);
    const std::size_t AlignedBytes  = alignup(Bytes, Region.PageSize);
    if (AlignedOffset + AlignedBytes > Region.ReservedSize) {
        return false;
    }

#if defined(_WIN32)
    // Windows 这里会直接分配物理页面
    void const *Committed = ::VirtualAlloc(Region.Base + AlignedOffset, AlignedBytes, MEM_COMMIT, PAGE_READWRITE);
    if (!Committed) {
        return false;
    }
#else
    // 对于支持 POSIX 标准的 mprotect(PROT_READ|WRITE) 也是只改变权限位, 依旧是只有真正用到才会分配
    if (::mprotect(Region.Base + AlignedOffset, AlignedBytes, PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
#endif

    // @note: 提交水位为原子, 允许同 region 并发 commit 时安全推进.
    size_t CommittedBytes = Region.CommittedSize.load(std::memory_order_relaxed);
    while (CommittedBytes < AlignedOffset + AlignedBytes &&
           !Region.CommittedSize.compare_exchange_weak(
               CommittedBytes,
               AlignedOffset + AlignedBytes,
               std::memory_order_relaxed,
               std::memory_order_relaxed)) {
    }
    return true;
}

bool VirtualMemory::decommit(VirtualRegion &Region, size_t Offset, size_t Bytes) noexcept {
    if (!Region.isValid()) {
        return false;
    }

    const std::size_t AlignedOffset = alignup(Offset, Region.PageSize);
    const std::size_t AlignedBytes  = alignup(Bytes, Region.PageSize);
    if (AlignedOffset + AlignedBytes > Region.ReservedSize) {
        return false;
    }

#if defined(_WIN32)
    if (::VirtualFree(Region.Base + AlignedOffset, AlignedBytes, MEM_DECOMMIT) == 0) {
        return false;
    }
#else
    if (::mprotect(Region.Base + AlignedOffset, AlignedBytes, PROT_NONE) != 0) {
        return false;
    }
#endif

    if (AlignedOffset + AlignedBytes >=
        Region.CommittedSize.load(std::memory_order_relaxed)) {
        Region.CommittedSize.store(AlignedOffset, std::memory_order_relaxed);
    }

    return true;
}

void VirtualMemory::release(VirtualRegion &Region) noexcept {
    if (!Region.isValid()) {
        return;
    }

#if defined(_WIN32)
    ::VirtualFree(Region.Base, 0, MEM_RELEASE);
#else
    ::munmap(Region.Base, Region.ReservedSize);
#endif

    Region = {};
}

#if defined(_WIN32)
[[nodiscard]] void *VirtualMemory::allocateWindows(
    void *Hint,
    const std::size_t Size,
    const DWORD AllocType,
    const DWORD Protect,
    const std::int32_t NumaNode) noexcept {
    if (NumaNode < 0) {
        return ::VirtualAlloc(Hint, Size, AllocType, Protect);
    }

    using VirtualAllocExNumaFn                     = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, DWORD, DWORD, DWORD);
    static VirtualAllocExNumaFn VirtualAllocExNuma =
        reinterpret_cast<VirtualAllocExNumaFn>(::GetProcAddress(
                                                                ::GetModuleHandleW(L"kernel32.dll"),
                                                                "VirtualAllocExNuma"));

    if (!VirtualAllocExNuma) {
        return ::VirtualAlloc(Hint, Size, AllocType, Protect);
    }

    return VirtualAllocExNuma(
                              ::GetCurrentProcess(),
                              Hint,
                              Size,
                              AllocType,
                              Protect,
                              static_cast<DWORD>(NumaNode));
}
#endif
}
