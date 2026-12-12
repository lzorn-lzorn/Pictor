#pragma once
// ============================================================================
// WorkStealingDeque.hpp — Chase-Lev 可增长 work-stealing 双端队列
// ============================================================================
//
// 经典 Chase-Lev 算法: 拥有者线程 LIFO push/pop(缓存局部性), 窃取线程 FIFO
// steal(公平性). Top/Bottom 各占独立缓存行, 单调递增且不回绕.
//
// 槽位直接存放 16 字节 Job(而非指针)且无数据竞争:
//   * push: 槽位写入严格先于 Bottom 的 release 存储; 写入目标 Bottom&Mask
//     只在 Bottom-Top < Capacity(未满)时发生, 此时该槽与任何窃取者已认领
//     的槽位(Top&Mask, Top < Bottom)必不重合;
//   * steal: 【先 CAS 赢取槽位、后读槽】—— 赢取者取得该槽位的独占读权.
//     拥有者后续 push 读 Top(acquire) 必见认领推进: 若未满, 其写入目标与
//     已认领槽不同; 若已满, 则先扩容换块, 旧块槽位不再被写. 因此"认领后读"
//     与任何并发写不同槽, 不存在写读同槽并发(撕裂); 认领失败的窃取者未读
//     任何槽位, 重试即可 —— 不存在"投机读 + CAS 事后失败"的复用竞争;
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
     * @note 先 CAS 赢取槽位、后读槽(见文件头注释的正确性论证): 认领失败时
     *       本线程从未读取任何槽位, 与拥有者 push 的复用写之间无数据竞争.
     */
    bool steal(Job& OutItem) noexcept {
        for (;;) {
            int64_t const Top    = Top_.load(std::memory_order_acquire);
            int64_t const Bottom = Bottom_.load(std::memory_order_acquire);
            if (Top >= Bottom) {
                return false;   // 空(近似视图)
            }
            // 认领槽位: 成功后本线程独占该槽的读权; 拥有者 pop 末位元素时
            // 同样经 Top CAS 竞争 —— 败者(读到已推进的 Top)直接重试.
            int64_t Expected = Top;
            if (!Top_.compare_exchange_strong(Expected, Top + 1,
                                              std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
                continue;
            }
            BufferHeader* const Buffer = Buffer_.load(std::memory_order_acquire);
            OutItem = Buffer->Slots[static_cast<size_t>(Top) & Buffer->Mask];
            return OutItem.isValid();
        }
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
