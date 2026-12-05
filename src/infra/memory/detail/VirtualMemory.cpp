#include "VirtualMemory.hpp"
#include "infra/memory/detail/MemoryBench.hpp"
#include <limits>

namespace pictor::infra::impl {
namespace {
constexpr auto Relaxed = std::memory_order_relaxed;
struct AtomicTotals {
    std::atomic<uint64_t> Count = 0;
    std::atomic<uint64_t> Bytes = 0;
    VirtualMemory::OperationTotals snapshot() const noexcept {
        return {
            .Count = Count.load(Relaxed),
            .Bytes = Bytes.load(Relaxed)
        };
    }
};
AtomicTotals          Reserves, Commits, Decommits, Releases;
std::atomic<uint64_t> LiveReserved  = 0;
std::atomic<uint64_t> Dropped       = 0;
std::atomic<bool>     CollectEvents = false;
std::atomic_flag      QueueLock     = ATOMIC_FLAG_INIT;
constexpr size_t      Capacity      = 1024;

struct EventQueue {
    MemoryEvent Events[Capacity] = {};
    size_t      Head             = 0;
    size_t      Size             = 0;
};
EventQueue& queue() noexcept {
    static EventQueue Queue;
    return Queue;
}

size_t rounded(size_t Bytes, size_t Page) noexcept {
    if (!Bytes || !Page) [[unlikely]] {
        return 0;
    }
    const size_t Padding = (Page - Bytes % Page) % Page;
    return Bytes > std::numeric_limits<size_t>::max() - Padding ? 0 : Bytes + Padding;
}

size_t rangeSize(const VirtualRegion& Region, size_t Offset, size_t Bytes) noexcept {
    if (!Region.isValid() || !Region.PageSize || Offset % Region.PageSize ||
        Offset >= Region.ReservedSize || Bytes > Region.ReservedSize - Offset) [[unlikely]] {
        return 0;
    }
    const size_t Length = rounded(Bytes, Region.PageSize);
    return Length <= Region.ReservedSize - Offset ? Length : 0;
}
}

void VirtualRegion::reset() noexcept {
    *this = VirtualRegion{};
}

size_t VirtualMemory::getSystemPageSize() noexcept {
    static const size_t Cached = []() -> size_t {
#if defined(_WIN32)
        SYSTEM_INFO Info{};
        ::GetSystemInfo(&Info);
        return Info.dwPageSize;
#else
        const long Value = ::sysconf(_SC_PAGESIZE);
        return Value > 0 ? static_cast<size_t>(Value) : 0;
#endif
    }();
    return Cached;
}

size_t VirtualMemory::getHugePageSize() noexcept {
#if defined(_WIN32)
    return ::GetLargePageMinimum();
#elif defined(__linux__) && defined(MAP_HUGETLB) && defined(MAP_HUGE_SHIFT)
    return size_t{1} << 21;
#else
    return 0;
#endif
}

VirtualMemory::Statistics VirtualMemory::getStatistics() noexcept {
    return {
        .Reserve           = Reserves.snapshot(),
        .Commit            = Commits.snapshot(),
        .Decommit          = Decommits.snapshot(),
        .Release           = Releases.snapshot(),
        .LiveReservedBytes = LiveReserved.load(Relaxed),
        .DroppedEvents     = Dropped.load(Relaxed)
    };
}

void VirtualMemory::bindEventBus(const MemoryEventBus* Bus) noexcept {
    CollectEvents.store(Bus != nullptr, Relaxed);
}

bool VirtualMemory::tryPopBackendEvent(MemoryEvent& Event) noexcept {
    if (QueueLock.test_and_set(std::memory_order_acquire)) {
        return false;
    }
    auto& [Events, Head, Size] = queue();
    const bool Found = Size != 0;
    if (Found) {
        Event = Events[Head];
        Head = (Head + 1) % Capacity;
        --Size;
    }
    QueueLock.clear(std::memory_order_release);
    return Found;
}

void VirtualMemory::emitBackendEvent(MemoryEventType Type, void* Base, size_t Bytes) noexcept {
    AtomicTotals* Totals;
    switch (Type) {
        case MemoryEventType::Reserve: Totals = &Reserves; LiveReserved.fetch_add(Bytes, Relaxed); break;
        case MemoryEventType::Commit: Totals = &Commits; break;
        case MemoryEventType::Decommit: Totals = &Decommits; break;
        case MemoryEventType::Release: Totals = &Releases; LiveReserved.fetch_sub(Bytes, Relaxed); break;
        default: return;
    }
    Totals->Bytes.fetch_add(Bytes, Relaxed);
    Totals->Count.fetch_add(1, Relaxed);
    if (!CollectEvents.load(Relaxed)) return;
    if (QueueLock.test_and_set(std::memory_order_acquire)) {
        Dropped.fetch_add(1, Relaxed);
        return;
    }
    if (auto&[Events, Head, Size] = queue(); Size < Capacity) {
        auto& Event = Events[(Head + Size++) % Capacity];
        Event.Type = Type;
        Event.UserPtr = Base;
        Event.Size = Bytes;
        Event.FromOS = true;
        Event.Timestamp = getTimestampNs();
        Event.ThreadId = std::this_thread::get_id();
    } else {
        Dropped.fetch_add(1, Relaxed);
    }
    QueueLock.clear(std::memory_order_release);
}

VirtualRegion VirtualMemory::map(size_t Bytes, bool Committed, bool Huge, int32_t Node) noexcept {
    const size_t Page = Huge ? getHugePageSize() : getSystemPageSize();
    const size_t Length = rounded(Bytes, Page);
    if (!Length)[[unlikely]] {
        return {};
    }
#if defined(_WIN32)
    const DWORD Flags = MEM_RESERVE | (Committed ? MEM_COMMIT : 0) | (Huge ? MEM_LARGE_PAGES : 0);
    void* Base = allocateWindows(nullptr, Length, Flags, PAGE_READWRITE, Node);
    if (!Base) return {};
#else
    int Flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(__linux__) && defined(MAP_HUGETLB) && defined(MAP_HUGE_SHIFT)
    if (Huge) Flags |= MAP_HUGETLB | (21 << MAP_HUGE_SHIFT);
#endif
    void* Base = ::mmap(nullptr, Length, Committed ? PROT_READ | PROT_WRITE : PROT_NONE, Flags, -1, 0);
    if (Base == MAP_FAILED) return {};
#endif
    VirtualRegion Region;
    Region.Base = static_cast<std::byte*>(Base);
    Region.ReservedSize = Length;
    Region.PageSize = Page;
    Region.HugePage = Huge;
#if defined(_WIN32)
    Region.NumaNode = Node;
#else
    (void)Node;
#endif
    Region.CommittedSize.store(Committed ? Length : 0, Relaxed);
    emitBackendEvent(MemoryEventType::Reserve, Base, Length);
    if (Committed) {
        emitBackendEvent(MemoryEventType::Commit, Base, Length);
    }
    return Region;
}

VirtualRegion VirtualMemory::reserve(size_t Bytes, bool, int32_t Node) noexcept {
    return map(Bytes, false, false, Node);
}

VirtualRegion VirtualMemory::reserveAndCommit(size_t Bytes, bool Huge, int32_t Node) noexcept {
    if (Huge) {
        auto Region = map(Bytes, true, true, Node);
        if (Region.isValid()) return Region;
    }
    return map(Bytes, true, false, Node);
}

bool VirtualMemory::commit(VirtualRegion& Region, size_t Offset, size_t Bytes) noexcept {
    const size_t Length = rangeSize(Region, Offset, Bytes);
    if (!Length) [[unlikely]] {
        return false;
    }
    const bool IsWhole = Offset == 0 && Length == Region.ReservedSize;
    if (Region.HugePage) {
        return IsWhole;
    }
    auto* Start = Region.Base + Offset;
#if defined(_WIN32)
    if (!::VirtualAlloc(Start, Length, MEM_COMMIT, PAGE_READWRITE)) {
        return false;
    }
#else
    if (::mprotect(Start, Length, PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
#endif
    if (IsWhole) {
        Region.CommittedSize.store(Length, Relaxed);
    }
    emitBackendEvent(MemoryEventType::Commit, Start, Length);
    return true;
}

bool VirtualMemory::decommit(VirtualRegion& Region, size_t Offset, size_t Bytes) noexcept {
    const size_t Length = rangeSize(Region, Offset, Bytes);
    if (!Length || Region.HugePage) [[unlikely]] {
        return false;
    }
    auto* Start = Region.Base + Offset;
#if defined(_WIN32)
    if (!::VirtualFree(Start, Length, MEM_DECOMMIT)) return false;
#else
    if (::mprotect(Start, Length, PROT_NONE) != 0) return false;
#if defined(__APPLE__)
    (void)::madvise(Start, Length, MADV_FREE);
#elif defined(__linux__)
    (void)::madvise(Start, Length, MADV_DONTNEED);
#endif
#endif
    Region.CommittedSize.store(0, Relaxed);
    emitBackendEvent(MemoryEventType::Decommit, Start, Length);
    return true;
}

bool VirtualMemory::release(VirtualRegion& Region) noexcept {
    if (!Region.isValid()) [[unlikely]] {
        return true;
    }
#if defined(_WIN32)
    if (!::VirtualFree(Region.Base, 0, MEM_RELEASE)) {
        return false; // F7: 失败时保留 Region 句柄, 调用方可重试, 避免地址空间永久泄漏
    }
#else
    if (::munmap(Region.Base, Region.ReservedSize) != 0) {
        return false;
    }
#endif
    emitBackendEvent(MemoryEventType::Release, Region.Base, Region.ReservedSize);
    Region.reset();
    return true;
}

#if defined(_WIN32)
void* VirtualMemory::allocateWindows(void* Hint, size_t Size, DWORD AllocType, DWORD Protect, int32_t NumaNode) noexcept {
    if (NumaNode >= 0) {
        using NumaFn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, DWORD, DWORD, DWORD);
        static const auto AllocateNuma = reinterpret_cast<NumaFn>(::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "VirtualAllocExNuma"));
        if (AllocateNuma) {
            return AllocateNuma(::GetCurrentProcess(), Hint, Size, AllocType, Protect, static_cast<DWORD>(NumaNode));
        }
    }
    return ::VirtualAlloc(Hint, Size, AllocType, Protect);
}
#endif
}
