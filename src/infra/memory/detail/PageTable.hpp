//
// PageTable.hpp — 两级页表: 4KB 页 -> MemSpan* 的无锁映射
//
// 替换 CentralPool 原先的"64 分片 RwSpinLock + unordered_map"页映射:
//   * 查找 = 2 次 acquire load, 无锁、无哈希、无节点追逐(多线程释放路径
//     不再有 shared_lock 的锁申请/解锁开销);
//   * 注册/反注册 = 逐页 release store(数组写), 远快于 hash insert/erase;
//   * 内存: L1 固定 2MB(.bss), L2 chunk 每 1GB 被触碰的地址空间 2MB,
//     从元数据预算惰性分配(独占 region, 计入 PageTableL2 类别并受核心
//     预算约束; 竞争失败方的冗余 chunk 直接归还系统).
//
// 并发时序与旧实现保持同一不变量: span 在分发任何块之前注册, 且仅在全部
// 块回收后(先置 isReleased)才反注册; 读取方发现 Released 或空条目时回退.
//

#ifndef PICTOR_PAGETABLE_HPP
#define PICTOR_PAGETABLE_HPP

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>

#include <infra/common/Basic.hpp>
#include <infra/memory/detail/MetadataBudget.hpp>
#include <infra/memory/detail/MemSpan.hpp>

namespace pictor::infra::impl{

class PageToSpanTable {
public:
    // @note: PageShift 为运行期成员(不再硬编码 4KB): 系统页大小为 16KB 的
    //        平台(Apple Silicon)下, 若仍按 12 位移, 注册地址(Base + I*16KB)
    //        与查询地址(Address >> 12)错位, 任何系统页内偏移 ≥4KB 的地址都会
    //        查不到 span, 导致释放路径误判. 现在按实际系统页大小取整.
    static constexpr size_t L1Bits = 18;  // L1 覆盖 2^36 页(4KB 页时为 256TB 虚拟地址)
    static constexpr size_t L2Bits = 18;  // 每个 L2 chunk 覆盖 2^18 页
    static constexpr size_t L1Size = size_t{1} << L1Bits;
    static constexpr size_t L2Size = size_t{1} << L2Bits;

    using Entry = std::atomic<MemSpan *>;

    struct Chunk {
        std::array<Entry, L2Size> Entries{};
    };

    /**
     * @brief 以系统页大小构造页表(页大小必须为 2 的幂, 否则回退 4KB).
     */
    explicit PageToSpanTable(const size_t PageSize) noexcept
        : PageShift(pictor::infra::isPowerOfTwo(PageSize) ? std::bit_width(PageSize) - 1 : 12) {
    }

    /**
     * @brief 注册一页(系统页对齐地址 -> span).
     * @param Address 页内任意地址(自动截断到页基址).
     */
    [[nodiscard]] bool registerPage(const std::uintptr_t Address, MemSpan *Span) noexcept {
        if (Entry *E = entryFor(Address)) {
            if (E->exchange(Span, std::memory_order_release) == nullptr) {
                RegisteredPages.fetch_add(1, std::memory_order_relaxed);
            }
            return true;
        }
        return false;
    }

    /**
     * @brief 反注册一页.
     */
    void unregisterPage(const std::uintptr_t Address) noexcept {
        if (Entry *E = entryFor(Address)) {
            if (E->exchange(nullptr, std::memory_order_release) != nullptr) {
                RegisteredPages.fetch_sub(1, std::memory_order_relaxed);
            }
        }
    }

    /**
     * @brief 查找页属主 span. 无锁: 两次 acquire load.
    * @return 属主 span; 未注册返回 nullptr。原子读取不保护描述符生命周期；调用方须从查表前到最后一次访问持有索引读锁。
     */
    [[nodiscard]] MemSpan *lookup(const std::uintptr_t Address) const noexcept {
        const std::uintptr_t Page = Address >> PageShift;
        const size_t         L1   = static_cast<size_t>(Page >> L2Bits);
        if (L1 >= L1Size) [[unlikely]] {
            return nullptr;
        }

        const Chunk *ChunkPtr = Level1[L1].load(std::memory_order_acquire);
        if (!ChunkPtr) {
            return nullptr;
        }

        const size_t L2 = static_cast<size_t>(Page & (L2Size - 1));
        return ChunkPtr->Entries[L2].load(std::memory_order_acquire);
    }

    /** @brief 当前注册页数(供统计). */
    [[nodiscard]] size_t registeredCount() const noexcept {
        return RegisteredPages.load(std::memory_order_relaxed);
    }

private:
    [[nodiscard]] Entry *entryFor(const std::uintptr_t Address) noexcept {
        const std::uintptr_t Page = Address >> PageShift;
        const size_t         L1   = static_cast<size_t>(Page >> L2Bits);
        if (L1 >= L1Size) [[unlikely]] {
            return nullptr;
        }

        Chunk *ChunkPtr = Level1[L1].load(std::memory_order_acquire);
        if (!ChunkPtr) {
            // 惰性创建 L2 chunk(2MB), 内存来自元数据预算(独占 region, 计入
            // PageTableL2 类别并受核心预算约束).
            const MetadataChunk ChunkMemory = MetadataBudget::self().acquireChunk(
                EMetadataCategory::PageTableL2, sizeof(Chunk), alignof(Chunk));
            if (!ChunkMemory.isValid()) [[unlikely]] {
                return nullptr;
            }

            auto *NewChunk = new (ChunkMemory.Base) Chunk();
            Chunk *Expected = nullptr;
            if (!Level1[L1].compare_exchange_strong(
                    Expected,
                    NewChunk,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                // 其他线程已创建: 本线程的冗余 chunk 直接归还系统
                // (此前来自单调 arena, 只能留作 2MB 浪费; 现在可整块回缩).
                MetadataBudget::self().releaseChunk(EMetadataCategory::PageTableL2, ChunkMemory);
                ChunkPtr = Expected;
            }
            else {
                ChunkPtr = NewChunk;
            }
        }

        const size_t L2 = static_cast<size_t>(Page & (L2Size - 1));
        return &ChunkPtr->Entries[L2];
    }

    std::array<std::atomic<Chunk *>, L1Size> Level1{}; // 2MB, .bss 零初始化
    std::atomic<size_t>                      RegisteredPages = 0;
    const size_t                             PageShift       = 12; // 运行期系统页位移(4KB→12, 16KB→14)
};

} // namespace pictor::infra::impl

#endif //PICTOR_PAGETABLE_HPP
