// RhiSystem.hpp — RHI 系统单例 + RHI 专用提交线程.
//
// 职责:
//   * 持有 IRHI/设备/图形队列/交换链与帧槽位(每槽: fence + 信号量对 + 命令列表);
//   * RhiThread: 专用提交线程 —— 引擎把"已录制的命令列表"经 std::move 交接进
//     任务队列(跨线程 move = 零引用计数原子操作), 线程内 submit + present 后
//     把列表归还槽位; fence 仍在槽位侧, 主线程以 fence 为复用边界;
//   * 多帧在途: 槽位数 = framesInFlight, 每槽独立信号量对(避免呈现引擎占用
//     信号量时的复用违规).

#pragma once

#include <engine/rhi/Rhi.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace pictor::rhi {

// RHI 专用提交线程(提交 + 呈现; 录制由引擎线程完成)
class RhiThread {
public:
    // 一帧提交任务: 所有权字段(shared_ptr)经 move 进出队列, 不产生计数流量
    struct FrameSubmit {
        uint32_t Slot{0};
        uint32_t ImageIndex{0};
        uint64_t Generation{0};
        std::shared_ptr<RCommandList> List;
        std::shared_ptr<RSemaphore> WaitSemaphore;    // imageAvailable[slot]
        std::shared_ptr<RSemaphore> SignalSemaphore;  // renderFinished[slot]
        std::shared_ptr<RFence> Fence;                // 槽位 fence(GPU 完成信号, 主线程侧等待)
    };

    RhiThread() = default;
    ~RhiThread();

    RhiThread(const RhiThread &) = delete;
    RhiThread &operator=(const RhiThread &) = delete;

    bool start(std::shared_ptr<RQueue> Queue, std::shared_ptr<RSwapchain> Swapchain, uint32_t SlotCount);
    void stop() noexcept;
    void submitFrame(FrameSubmit &&Submit);
    // 取回一个已完成任务(提交+呈现均已入队); 无则返回 false
    bool tryReclaim(FrameSubmit &Out);
    // 提交确认栅栏: 主线程在等待槽位 fence 前必须确认该槽位上一轮提交已执行
    // (否则 wait 会与 RhiThread 的 vkQueueSubmit 构成跨线程 fence 使用冲突)
    bool slotCommitted(uint32_t Slot) noexcept;
    void clearSlotCommitted(uint32_t Slot) noexcept;
    void waitSlotCommitted(uint32_t Slot);
    [[nodiscard]] uint32_t pendingFrames() const noexcept { return Pending.load(std::memory_order_relaxed); }

private:
    void run() noexcept;

    std::shared_ptr<RQueue> Queue;
    std::shared_ptr<RSwapchain> Swapchain;   // 呈现目标(线程持有引用)
    std::thread Worker;
    std::mutex Mutex;
    std::condition_variable Condition;
    std::deque<FrameSubmit> Tasks;
    std::deque<FrameSubmit> Released;
    std::vector<uint8_t> SlotCommitted;      // 每槽位"上一轮提交已执行"标志
    bool Stopping = false;
    std::atomic<uint32_t> Pending{0};
};

// RHI 系统单例
class RhiSystem {
public:
    static RhiSystem &self();

    RhiSystem(const RhiSystem &) = delete;
    RhiSystem &operator=(const RhiSystem &) = delete;

    // 初始化后端与提交线程; 失败返回 false
    bool initialize(void *NativeWindowHandle, uint32_t Width, uint32_t Height, uint32_t FramesInFlight = 2);
    void shutdown() noexcept;
    [[nodiscard]] bool isInitialized() const noexcept { return Device != nullptr; }

    // 帧槽位(录制任务上下文)
    struct FrameSlot {
        uint32_t Index{0};
        uint32_t ImageIndex{0};
        uint64_t Generation{0};
    };

    // 主线程: 等待槽位 fence 可用 → acquire; 无可用槽位/交换链过期返回 nullopt
    [[nodiscard]] std::optional<FrameSlot> beginFrame();

    // 录制线程: 取槽位命令列表(所有权留在槽位, 录制期独占)
    [[nodiscard]] std::shared_ptr<RCommandList> commandList(uint32_t Slot) const;

    // 主线程: 录制完成后把列表 move 到提交线程(零原子交接)
    void submitFrame(FrameSlot Slot);

    // 窗口尺寸变化后调用(交换链重建)
    void onResize(uint32_t Width, uint32_t Height);

    // 资源访问(资源创建/管线创建用)
    [[nodiscard]] rhi::RDevice &device() { return *Device; }
    [[nodiscard]] const std::shared_ptr<rhi::RSwapchain> &swapchain() const { return Swapchain; }
    [[nodiscard]] uint32_t framesInFlight() const noexcept { return FramesInFlight; }
    [[nodiscard]] uint64_t frameIndex() const noexcept { return FrameIndex; }

private:
    RhiSystem() = default;
    ~RhiSystem();

    struct Slot {
        std::shared_ptr<RFence> Fence;
        std::shared_ptr<RSemaphore> ImageAvailable;
        std::shared_ptr<RSemaphore> RenderFinished;
        std::shared_ptr<RCommandList> List;
    };

    std::unique_ptr<IRHI> Rhi;
    std::shared_ptr<RDevice> Device;
    std::shared_ptr<RQueue> Queue;
    std::shared_ptr<RSwapchain> Swapchain;
    std::vector<Slot> Slots;
    uint32_t FramesInFlight = 2;
    uint64_t FrameIndex = 0;
    RhiThread SubmitThread;
};

} // namespace pictor::rhi
