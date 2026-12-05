//
// ScratchAllocator.hpp — 每线程双缓冲 bump 帧分配器 (Frame / Scratch Arena)
//
// 与 AllocatorFacade(通用堆) 平级的独立子系统, 定位是"帧内临时、帧尾整体回收"的
// 临时工作区(scratch), 第一客户是 GPU staging/上传缓冲与 CPU 临时容器.
//
// 设计要点:
//   * 热路径: 每线程 TLS 双缓冲(A/B) + bump 指针线性分配 —— 无锁、无原子、无
//             per-block free; 帧尾 reset() 整体回收.
//   * slab:    直接 PageAllocator::acquirePages 供页(完全不过 size class).
//   * 溢出:    超过 MaxBumpAllocation 或超页对齐的大块 fallback 到通用堆
//             (AllocatorFacade, Lifetime::Transient) 并打 ScratchResourceId tag.
//   * 解耦:    setCurrentFrame 只打帧号 tag, reset() 才是唯一回收入口 —— 两者
//             解耦, 回收时机由帧驱动(通常按 GPU fence)决定, 而非帧号推进.
//
// 使用契约(违反即 UB):
//   1. 线程亲和:   分配的内存仅限本线程使用;
//   2. 无逐块 free: arena 内存只有 reset()(整体) 与 release(mark)(回卷) 两种回收;
//   3. 生命周期:    指针有效到下一次 reset()/release(mark), 过期访问是 UAF;
//   4. 无析构:      arena 不调用析构函数, 只放 trivial 类型或显式析构;
//   5. LIFO:        mark/release 严格后进先出, 且必须在同一帧同一缓冲内配对;
//   6. 帧驱动时序:  beginFrame(id) = swap() + setCurrentFrame(id); reset() 回收
//                   "非活跃"缓冲(须确认其消费者/fence 已完成).
//

#ifndef PICTOR_SCRATCHALLOCATOR_HPP
#define PICTOR_SCRATCHALLOCATOR_HPP

#include <cstddef>
#include <cstdint>
#include <limits>

#include <infra/common/Exception.hpp>

namespace pictor::infra{

/**
 * @brief 预留的 scratch 溢出资源域(打 tag 用, 供 MemoryTracker 按域统计).
 * @note 位于资源 id 高位区间, 与默认 0 及用户资源 id 隔离.
 */
inline constexpr uint32_t ScratchResourceId = 0xFFFFFF00u;

/**
 * @brief 帧分配器运行时配置(须在首次使用前 configure).
 */
struct ScratchAllocatorConfig {
    size_t SlabBytes            = 4u * 1024u * 1024u;  // 默认 slab 大小(页对齐)
    size_t MaxBumpAllocation    = 1u * 1024u * 1024u;  // 超过此值溢出通用堆
    size_t MaxRetainedSlabBytes = 64u * 1024u * 1024u; // 每线程空闲 slab 池保留上限
};

/**
 * @brief 当前线程帧分配器统计快照.
 */
struct ScratchStats {
    size_t   ActiveUsedBytes     = 0; // 活跃帧 bump 已用字节
    size_t   ActivePeakBytes     = 0; // 活跃帧 bump 峰值
    size_t   ActiveSlabCount     = 0; // 活跃帧 slab 数
    size_t   ActiveOverflowCount = 0; // 活跃帧溢出块数
    size_t   ActiveOverflowBytes = 0; // 活跃帧溢出字节
    size_t   RetainedSlabCount   = 0; // 空闲池 slab 对象数
    size_t   RetainedSlabBytes   = 0; // 空闲池保留的 backing 字节
    uint32_t CurrentFrame        = 0; // 当前逻辑帧号
    uint8_t  Active              = 0; // 当前写入缓冲下标(0/1)
    bool     Dirty               = false;
};

class ScratchAllocator {
public:
    /**
     * @brief 不透明 mark 句柄: 记录 mark() 时刻的 bump/溢出链位置.
     * @note 字段仅供内部解释; 使用者不得读取或修改. 句柄须在同一帧、同一
     *       活跃缓冲内与 release() 配对, 且严格 LIFO.
     */
    struct Mark {
        void*    Slab         = nullptr;
        void*    Offset       = nullptr;
        void*    OverflowHead = nullptr;
        uint32_t FrameId      = 0;
        uint32_t Active       = 0;
    };

    // ============================ 配置 ======================================

    /** @brief 首次使用前配置; 之后调用返回 false(与 AllocatorFacade::configure 同契约). */
    static bool configure(const ScratchAllocatorConfig &Config);

    [[nodiscard]] static const ScratchAllocatorConfig &getConfig() noexcept;

    // ============================ 帧生命周期 ================================

    /** @brief 只记录当前逻辑帧号(打 tag 用). 幂等、无内存副作用. */
    static void setCurrentFrame(uint32_t Frame) noexcept;

    [[nodiscard]] static uint32_t getCurrentFrame() noexcept;

    /** @brief 便捷入口: = swap() + setCurrentFrame(Frame). 帧开始时调用. */
    static void beginFrame(uint32_t Frame) noexcept;

    /** @brief 翻转活跃缓冲(A↔B): 当前缓冲变为 in-flight, 另一缓冲变为可写. */
    static void swap() noexcept;

    /**
     * @brief 回收"非活跃"缓冲(slab 归还池/页、溢出块逐块释放).
     * @note 调用方须保证该缓冲的消费者(GPU fence / 异步 job)已全部完成;
     *       本函数与 setCurrentFrame 解耦 —— 帧号推进绝不自动触发回收.
     */
    static void reset() noexcept;

    // ============================ 分配 ======================================

    /**
     * @brief 从当前线程帧缓冲分配对齐内存(bump, 无头).
     * @param Size size_t 请求字节(>0).
     * @param Alignment size_t 2 的幂对齐(上限 1MB; 超页对齐走溢出).
     * @return void* 内存地址; 失败抛 std::bad_alloc.
     */
    [[nodiscard]] static void *allocate(
        const size_t Size,
        const size_t Alignment = alignof(std::max_align_t));

    /** @brief 分配并零填充. */
    [[nodiscard]] static void *allocateZeroed(
        const size_t Size,
        const size_t Alignment = alignof(std::max_align_t));

    /** @brief 分配 raw 未初始化存储, 不构造对象(调用方负责放置构造). */
    template<typename Ty>
    [[nodiscard]] static Ty *allocateObject() {
        return static_cast<Ty *>(allocate(sizeof(Ty), alignof(Ty)));
    }

    /** @brief 分配 N 个元素的 raw 未初始化存储(调用方负责放置构造). */
    template<typename Ty>
    [[nodiscard]] static Ty *allocateArray(const size_t Count) {
        if (Count > (std::numeric_limits<size_t>::max)() / sizeof(Ty)) [[unlikely]] {
            throwBadAllocException();
        }
        return static_cast<Ty *>(allocate(Count * sizeof(Ty), alignof(Ty)));
    }

    // ============================ 嵌套 scratch ==============================

    /** @brief 捕获当前 bump/溢出位置, 供 release() 回卷(嵌套重入). */
    [[nodiscard]] static Mark mark() noexcept;

    /** @brief 回卷到 MarkHandle: 归还其后的 slab、释放其后的溢出块. */
    static void release(const Mark &MarkHandle) noexcept;

    // ============================ 线程退出 ==================================

    /** @brief 归还本线程全部 slab/溢出(工作线程退出时调用). */
    static void onThreadExit() noexcept;

    // ============================ 观测 ======================================

    [[nodiscard]] static ScratchStats getStats() noexcept;
};

} // namespace pictor::infra

#endif //PICTOR_SCRATCHALLOCATOR_HPP
