#pragma once
// ============================================================================
// WorkStealingDeque.hpp — Chase-Lev 可增长 work-stealing 双端队列
// ============================================================================
//
// 经典 Chase-Lev 算法: 拥有者线程 LIFO push/pop(缓存局部性), 窃取线程 FIFO
// steal(公平性). Top/Bottom 各占独立缓存行, 单调递增且不回绕.
//
// 槽位直接存放 16 字节 Job(而非指针)且无数据竞争:
//   * push: 槽位写入严格先于 Bottom 的 release 存储;
//   * steal: 【先读槽、后 CAS 认领】(经典 Chase-Lev / Lê 修正算法顺序)——
//     读取在程序序上先于认领, 因此任何"看见 Top 已推进"的拥有者动作都经
//     acquire 与认领 CAS 的 release 同步而晚于该读取:
//       - 满队列边界(Bottom-Top == Capacity): push 无扩容时写目标与认领槽
//         同槽 —— 但该写入晚于认领者的读取, 认领者拿到的仍是旧条目, 新条目
//         留在队列中由后续认领, 无双执行、无撕裂读;
//       - 扩容拷贝范围 [Top, Bottom) 以拥有者观察到的 Top 为准: 若观察值
//         已推进(槽被跳过), 则认领者要么早已读过旧块(旧块退役后不再被写),
//         要么其认领 CAS 必败(读数作废, 绝不返回).
//     认领失败时的作废读数在扩容竞态下可能来自未初始化槽位 —— 属 Chase-Lev
//     修正算法的固有性质(读数绝不逃逸, 无实际危害);
//   * 增长: 仅拥有者触发; 旧 buffer 延迟到析构归还(窃取者可能仍持有旧指针).

#include <atomic>
#include <cstdint>
#include <vector>

#include <infra/common/Basic.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/task/Job.hpp>

namespace infra::task {

class WorkStealingDeque {
    /**
     * @brief 环形槽位块: Mask 与槽位指针同驻, 保证窃取者读到的 buffer 与
     *        容量一致; Slots 指向紧随本头之后的存储(见 allocateBuffer).
     * @note 不再使用 Job[1] 伪弹性数组(下标大于零即越界 UB): Job 平凡
     *       可拷贝, 分配器返回的原始存储按 C++20 P0593(隐式对象创建)在
     *       首字节被赋值时开始生命周期, 槽位经赋值写入即合法.
     */
    struct BufferHeader {
        size_t Mask;   // 容量 - 1(2 的幂)
        Job*   Slots;  // 槽位数组(与头同块分配, 紧随其后)
    };

public:
    static constexpr size_t InitialCapacity = 128;

    WorkStealingDeque() { growTo(InitialCapacity); }

    ~WorkStealingDeque() {
        for (BufferHeader* Buffer : RetiredBuffers_) {
            freeBuffer(Buffer);
        }
        freeBuffer(Buffer_.load(std::memory_order_relaxed));
    }

    WorkStealingDeque(WorkStealingDeque const&) = delete;
    WorkStealingDeque& operator=(WorkStealingDeque const&) = delete;

    /**
     * @brief 从底部压入任务(仅拥有者线程).
     * @param Item Job  任务.
     */
    void push(Job Item) noexcept {
        int64_t const Bottom = Bottom_.load(std::memory_order_relaxed);
        int64_t const Top    = Top_.load(std::memory_order_acquire);
        BufferHeader* Buffer = Buffer_.load(std::memory_order_relaxed);

        if (Bottom - Top >= static_cast<int64_t>(Buffer->Mask + 1)) {
            size_t const NewCapacity = (Buffer->Mask + 1) * 2;
            BufferHeader* const NewBuffer = allocateBuffer(NewCapacity);
            for (int64_t Index = Top; Index < Bottom; ++Index) {
                NewBuffer->Slots[static_cast<size_t>(Index) & NewBuffer->Mask] =
                    Buffer->Slots[static_cast<size_t>(Index) & Buffer->Mask];
            }
            Buffer_.store(NewBuffer, std::memory_order_release);
            RetiredBuffers_.push_back(Buffer);
            Buffer = NewBuffer;
        }

        Buffer->Slots[static_cast<size_t>(Bottom) & Buffer->Mask] = Item;
        Bottom_.store(Bottom + 1, std::memory_order_release);
    }

    /**
     * @brief 从底部弹出任务(LIFO, 仅拥有者线程).
     * @param OutItem Job&  输出任务.
     * @return bool  弹出成功为 true.
     */
    bool pop(Job& OutItem) noexcept {
        int64_t const Bottom = Bottom_.load(std::memory_order_relaxed);
        BufferHeader* const Buffer = Buffer_.load(std::memory_order_relaxed);
        Bottom_.store(Bottom - 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t Top = Top_.load(std::memory_order_relaxed);

        if (Top <= Bottom - 1) {
            OutItem = Buffer->Slots[static_cast<size_t>(Bottom - 1) & Buffer->Mask];
            if (Top == Bottom - 1) {
                if (!Top_.compare_exchange_strong(
                        Top, Top + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                    OutItem = Job{};
                }
                // 经典 Chase-Lev 关键一步: 与窃取者竞争唯一元素的分支中,
                // CAS 无论成败 Top 都已推进到 t+1 == Bottom, 必须把 Bottom
                // 恢复到与之对齐 —— 否则下一 push 落在 Top 之下的槽位, 任务
                // 永久不可见(表现为 push 后 size()==0 且任务丢失).
                Bottom_.store(Bottom, std::memory_order_relaxed);
            }
            return OutItem.isValid();
        }

        // 空分支: 恢复 Bottom(Top > Bottom-1 时必有 Top == Bottom, 等价于对齐).
        Bottom_.store(Bottom, std::memory_order_relaxed);
        return false;
    }

    /**
     * @brief 从顶部窃取任务(FIFO, 任意线程).
     * @param OutItem Job&  输出任务.
     * @return bool  窃取成功为 true.
     * @note 先读槽、后认领(CAS): 读取在程序序上先于认领 —— 满队列边界下
     *       "看见 Top 已推进"的拥有者写入/扩容拷贝必然晚于本次读取(见文件头
     *       论证), 返回的条目与队列中条目绝不重叠(无双执行、无同槽写读撕裂).
     *       认领失败(与其它窃取者/pop 竞争)时读数作废返回 false, 条目留给胜者.
     */
    bool steal(Job& OutItem) noexcept {
        int64_t const Top    = Top_.load(std::memory_order_acquire);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t const Bottom = Bottom_.load(std::memory_order_acquire);
        if (Top >= Bottom) {
            return false;   // 空(近似视图)
        }

        // 先读槽(此刻尚无任何"看见认领"的写者能触碰该槽)……
        BufferHeader* const Buffer = Buffer_.load(std::memory_order_acquire);
        OutItem = Buffer->Slots[static_cast<size_t>(Top) & Buffer->Mask];
        // ……后认领: 拥有者 pop 末位元素同样经 Top CAS 竞争, 败者读数作废.
        int64_t Expected = Top;
        if (!Top_.compare_exchange_strong(Expected, Top + 1,
                                          std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
            return false;
        }
        return OutItem.isValid();
    }

    /**
     * @brief 当前元素个数(近似值, 供统计).
     */
    [[nodiscard]] size_t size() const noexcept {
        int64_t const Bottom = Bottom_.load(std::memory_order_relaxed);
        int64_t const Top    = Top_.load(std::memory_order_relaxed);
        int64_t const Size   = Bottom - Top;
        return Size > 0 ? static_cast<size_t>(Size) : 0;
    }

private:
    /**
     * @brief 分配容量为 Capacity 的槽位块并写掩码与槽位指针.
     * @note 头与槽位同块分配, 一次分配一次归还; Slots 指向紧随头之后的存储.
     */
    [[nodiscard]] static BufferHeader* allocateBuffer(size_t const Capacity) {
        size_t const Bytes = sizeof(BufferHeader) + Capacity * sizeof(Job);
        BufferHeader* const Buffer = static_cast<BufferHeader*>(AllocatorFacade::allocate(
            Bytes, alignof(BufferHeader), TaskResourceId, false, false));
        Buffer->Mask  = Capacity - 1;
        Buffer->Slots = reinterpret_cast<Job*>(Buffer + 1);
        return Buffer;
    }

    /**
     * @brief 归还槽位块(尺寸由内嵌掩码反推).
     */
    static void freeBuffer(BufferHeader* Buffer) noexcept {
        if (Buffer == nullptr) {
            return;
        }
        size_t const Bytes = sizeof(BufferHeader) + (Buffer->Mask + 1) * sizeof(Job);
        AllocatorFacade::deallocate(Buffer, Bytes, alignof(BufferHeader), TaskResourceId);
    }

    /**
     * @brief 初始化缓冲区(仅构造期).
     */
    void growTo(size_t const Capacity) {
        BufferHeader* const Buffer = allocateBuffer(Capacity);
        Buffer_.store(Buffer, std::memory_order_relaxed);
    }

    alignas(CacheLineSize) std::atomic<int64_t> Top_{0};
    alignas(CacheLineSize) std::atomic<int64_t> Bottom_{0};
    std::atomic<BufferHeader*> Buffer_{nullptr};
    std::vector<BufferHeader*> RetiredBuffers_;   // 仅拥有者访问; 析构统一归还
};

} // namespace infra::task
