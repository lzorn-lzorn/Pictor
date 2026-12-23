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
#include <infra/common/Export.hpp>

#include <infra/rhi/Rhi.hpp>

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

    // 提交线程任务: acquire / 提交+呈现 / 交换链重建 三种.
    // 交换链的全部操作(acquire 与 present)都收在本线程 —— MoltenVK 要求
    // vkAcquireNextImageKHR 与 vkQueuePresentKHR 同线程, 跨线程会导致
    // drawable 争用: acquire 长时间阻塞, 主线程事件泵停转(旋转等待光标).
    struct Task {
        enum class EKind : uint8_t { Acquire, Submit, Resize } Kind{EKind::Submit};
        uint32_t Slot{0};
        uint32_t ImageIndex{0};
        uint64_t Generation{0};
        uint32_t ResizeWidth{0};
        uint32_t ResizeHeight{0};
        std::shared_ptr<RCommandList> List;
        std::shared_ptr<RSemaphore> WaitSemaphore;    // Acquire: imageAvailable; Submit: 等待
        std::shared_ptr<RSemaphore> SignalSemaphore;  // Submit: renderFinished
        std::shared_ptr<RFence> Fence;                // Submit: 槽位 fence
    };

    // acquire 结果(提交线程执行, 主线程读取)
    struct AcquireOutcome {
        rhi::EAcquireStatus Status{rhi::EAcquireStatus::NotReady};
        uint32_t            ImageIndex{0};
        uint64_t            Generation{0};
    };

    RhiThread() = default;
    ~RhiThread();

    RhiThread(const RhiThread &) = delete;
    RhiThread &operator=(const RhiThread &) = delete;

    bool start(std::shared_ptr<RDevice> Device, std::shared_ptr<RQueue> Queue,
               std::shared_ptr<RSwapchain> Swapchain, uint32_t SlotCount);
    void stop() noexcept;
    void submitFrame(FrameSubmit &&Submit);
    // 取回一个已完成任务(提交+呈现均已入队); 无则返回 false
    bool tryReclaim(FrameSubmit &Out);
    // 提交确认栅栏: 主线程在等待槽位 fence 前必须确认该槽位上一轮提交已执行
    // (否则 wait 会与 RhiThread 的 vkQueueSubmit 构成跨线程 fence 使用冲突)
    bool slotCommitted(uint32_t Slot) noexcept;
    void clearSlotCommitted(uint32_t Slot) noexcept;
    void waitSlotCommitted(uint32_t Slot);
    void clearPending() noexcept;

    // acquire / 重建任务(主线程入队并等待结果; 执行在提交线程)
    void enqueueAcquire(uint32_t Slot, std::shared_ptr<RSemaphore> ImageAvailable);
    [[nodiscard]] AcquireOutcome waitAcquireResult(uint32_t Slot);
    void enqueueResize(uint32_t Width, uint32_t Height);
    void waitResizeDone();

    [[nodiscard]] uint32_t pendingFrames() const noexcept { return Pending.load(std::memory_order_relaxed); }

private:
    void run() noexcept;

    // 设备引用(评审 2026-12-23: Resize 任务的 waitIdle 归一化到本线程 ——
    // 渲染线程直调 Device->waitIdle 与在途提交并发使用队列, 触发校验层
    // vkDeviceWaitIdle / vkQueueSubmit2 THREADING ERROR).
    std::shared_ptr<RDevice> Device;
    std::shared_ptr<RQueue> Queue;
    std::shared_ptr<RSwapchain> Swapchain;   // 呈现目标(线程持有引用)
    std::thread Worker;
    std::mutex Mutex;
    std::condition_variable Condition;
    std::deque<Task> Tasks;
    std::deque<FrameSubmit> Released;
    std::vector<uint8_t> SlotCommitted;      // 每槽位"上一轮提交已执行"标志
    std::vector<AcquireOutcome> AcquireOutcomes;  // 每槽位 acquire 结果
    std::vector<uint8_t> AcquireDone;             // 每槽位 acquire 完成标志
    bool ResizeDone = true;                       // 重建完成标志(初始视为完成)
    bool Stopping = false;
    std::atomic<uint32_t> Pending{0};
};

// RHI 系统单例
class PICTOR_CORE_API RhiSystem {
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

    // 主线程: 等待全部在途帧完成(逐槽位 fence, 不触碰队列对象 —— 供关闭路径
    // 在 RhiThread 仍存活时安全排空 GPU; vkDeviceWaitIdle 会与提交线程的
    // 队列使用构成跨线程冲突, 不能在此时调用)
    void waitForAllFrames();

    // 窗口尺寸变化后调用(交换链重建)
    void onResize(uint32_t Width, uint32_t Height);

    // 资源访问(资源创建/管线创建用)
    [[nodiscard]] rhi::RDevice &device() { return *Device; }
    [[nodiscard]] const std::shared_ptr<rhi::RSwapchain> &swapchain() const { return Swapchain; }
    [[nodiscard]] uint32_t framesInFlight() const noexcept { return FramesInFlight; }
    [[nodiscard]] uint64_t frameIndex() const noexcept { return FrameIndex; }
    // 当前交换链尺寸(视口/裁剪用; 随 initialize / onResize 更新)
    [[nodiscard]] uint32_t swapchainWidth() const noexcept { return SwapchainWidth; }
    [[nodiscard]] uint32_t swapchainHeight() const noexcept { return SwapchainHeight; }

private:
    RhiSystem() = default;
    ~RhiSystem();

    struct Slot {
        std::shared_ptr<RFence> Fence;
        std::shared_ptr<RSemaphore> ImageAvailable;   // acquire 完成信号(槽位维度, 同线程顺序消费)
        std::shared_ptr<RCommandList> List;
    };

    std::unique_ptr<IRHI> Rhi;
    std::shared_ptr<RDevice> Device;
    std::shared_ptr<RQueue> Queue;
    std::shared_ptr<RSwapchain> Swapchain;
    std::vector<Slot> Slots;
    // 渲染完成信号量(图像维度): 提交按图像索引置位, 呈现按同一图像索引等待.
    // 与槽位维度解耦后, 同一信号量只在"该图像被重新 acquire"(上次呈现必已
    // 退休)之后才会被再次置位, 消除跨图像混叠的校验违例与偶发 drawable 卡死.
    std::vector<std::shared_ptr<RSemaphore>> RenderFinishedByImage;
    uint32_t FramesInFlight = 2;
    uint64_t FrameIndex = 0;
    uint32_t SwapchainWidth = 0;     // 当前交换链尺寸(重建后更新)
    uint32_t SwapchainHeight = 0;
    RhiThread SubmitThread;
};

} // namespace pictor::rhi
