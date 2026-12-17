// RhiSystem.cpp — RHI 系统单例与提交线程实现.

#include <engine/rhi/RhiSystem.hpp>

#include <algorithm>
#include <array>
#include <cstdio>

namespace pictor::rhi {

// ===========================================================================
// RhiThread
// ===========================================================================

RhiThread::~RhiThread() {
    stop();
}

bool RhiThread::start(std::shared_ptr<RQueue> InQueue, std::shared_ptr<RSwapchain> InSwapchain, uint32_t SlotCount) {
    if (!InQueue || !InSwapchain || Worker.joinable()) {
        return false;
    }
    Queue = std::move(InQueue);
    Swapchain = std::move(InSwapchain);
    SlotCommitted.assign(SlotCount, 1);   // 首帧所有槽位视为"已提交"(无在途)
    Stopping = false;
    Worker = std::thread(&RhiThread::run, this);
    return true;
}

void RhiThread::stop() noexcept {
    {
        std::lock_guard Lock(Mutex);
        if (!Worker.joinable()) {
            return;
        }
        Stopping = true;
    }
    Condition.notify_all();
    Worker.join();
    Queue.reset();
    Swapchain.reset();
}

void RhiThread::submitFrame(FrameSubmit &&Submit) {
    {
        std::lock_guard Lock(Mutex);
        if (Stopping) {
            return;
        }
        Tasks.push_back(std::move(Submit));   // move 交接: 零引用计数原子
    }
    Pending.fetch_add(1, std::memory_order_relaxed);
    Condition.notify_one();
}

bool RhiThread::tryReclaim(FrameSubmit &Out) {
    std::lock_guard Lock(Mutex);
    if (Released.empty()) {
        return false;
    }
    Out = std::move(Released.front());
    Released.pop_front();
    return true;
}

bool RhiThread::slotCommitted(uint32_t Slot) noexcept {
    std::lock_guard Lock(Mutex);
    return Slot >= SlotCommitted.size() || SlotCommitted[Slot] != 0;
}

void RhiThread::clearSlotCommitted(uint32_t Slot) noexcept {
    std::lock_guard Lock(Mutex);
    if (Slot < SlotCommitted.size()) {
        SlotCommitted[Slot] = 0;
    }
}

void RhiThread::waitSlotCommitted(uint32_t Slot) {
    std::unique_lock Lock(Mutex);
    Condition.wait(Lock, [&] { return Stopping || Slot >= SlotCommitted.size() || SlotCommitted[Slot] != 0; });
}

void RhiThread::run() noexcept {
    for (;;) {
        FrameSubmit Task;
        {
            std::unique_lock Lock(Mutex);
            Condition.wait(Lock, [&] { return Stopping || !Tasks.empty(); });
            if (Stopping && Tasks.empty()) {
                break;
            }
            Task = std::move(Tasks.front());
            Tasks.pop_front();
        }
        try {
            // 提交: 等待图像可用 → 信号渲染完成; fence 由槽位持有(主线程侧等待)
            std::array<rhi::SemaphoreWaitInfo, 1> Waits{
                rhi::SemaphoreWaitInfo{ Task.WaitSemaphore, rhi::EShaderStage_t::Pixel } };
            std::array<std::shared_ptr<rhi::RSemaphore>, 1> Signals{ Task.SignalSemaphore };
            std::array<std::shared_ptr<rhi::RCommandList>, 1> Lists{ Task.List };
            rhi::QueueSubmitDescriptor Submit;
            Submit.Waits = Waits;
            Submit.Signals = Signals;
            Submit.CommandLists = Lists;
            Submit.Fence = Task.Fence;   // GPU 完成信号(槽位 fence)
            Queue->submit(Submit);
        } catch (const std::exception &Error) {
            std::fprintf(stderr, "[rhi] 提交失败: %s\n", Error.what());
        }
        try {
            // 呈现(等待渲染完成; 代际/过期由后端校验并置 OutOfDate 状态)
            std::array<std::shared_ptr<rhi::RSemaphore>, 1> Waits{ Task.SignalSemaphore };
            rhi::PresentDescriptor Present;
            Present.Swapchain = Swapchain;
            Present.ImageIndex = Task.ImageIndex;
            Present.Generation = Task.Generation;
            Present.Waits = Waits;
            Queue->present(Present);
        } catch (const std::exception &Error) {
            std::fprintf(stderr, "[rhi] 呈现失败: %s\n", Error.what());
        }
        Pending.fetch_sub(1, std::memory_order_relaxed);
        {
            std::lock_guard Lock(Mutex);
            Released.push_back(std::move(Task));   // 列表随任务归还(主线程回收)
            if (Released.back().Slot < SlotCommitted.size()) {
                SlotCommitted[Released.back().Slot] = 1;   // 提交确认: 该槽位 fence 已交给 vkQueueSubmit
            }
        }
        Condition.notify_all();
    }
}

// ===========================================================================
// RhiSystem
// ===========================================================================

RhiSystem &RhiSystem::self() {
    static RhiSystem Instance;
    return Instance;
}

RhiSystem::~RhiSystem() {
    shutdown();
}

bool RhiSystem::initialize(void *NativeWindowHandle, uint32_t Width, uint32_t Height, uint32_t InFramesInFlight) {
    if (Device) {
        return true;
    }
    FramesInFlight = std::max(1u, InFramesInFlight);
    try {
        Rhi = CreateVulkanRHI();
        Rhi->initialize(NativeWindowHandle);

        // 引擎通过适配器索引选择(0 = 首选); 详细评分在 VulkanRHI 内部完成
        Device = Rhi->createDevice(0, {});
        if (!Device) {
            Rhi.reset();
            return false;
        }
        Queue = Device->getQueue(rhi::ECommandQueueType::Graphics);

        rhi::SwapchainDescriptor SwapDesc;
        SwapDesc.Width = Width;
        SwapDesc.Height = Height;
        SwapDesc.PreferredFormat = rhi::EFormat::BGRA8_sRGB;
        SwapDesc.PreferredPresentMode = rhi::EPresentMode::Mailbox;
        SwapDesc.MinImageCount = 3;   // 多帧在途 + Mailbox 需要 ≥ 槽位数 + 1
        Swapchain = Device->createSwapchain(SwapDesc);

        // 帧槽位: 每槽独立 fence + 信号量对
        Slots.resize(FramesInFlight);
        for (auto &Slot : Slots) {
            Slot.Fence = Device->createFence(true);   // 首个槽位初始可用
            Slot.ImageAvailable = Device->createSemaphore();
            Slot.RenderFinished = Device->createSemaphore();
            Slot.List = Device->createCommandList();
        }

        if (!SubmitThread.start(Queue, Swapchain, FramesInFlight)) {
            Slots.clear();
            Swapchain.reset();
            Device.reset();
            Rhi.reset();
            return false;
        }
        return true;
    } catch (const std::exception &Error) {
        std::fprintf(stderr, "[rhi] 初始化失败: %s\n", Error.what());
        Slots.clear();
        Swapchain.reset();
        Device.reset();
        Rhi.reset();
        return false;
    }
}

void RhiSystem::shutdown() noexcept {
    SubmitThread.stop();
    if (Device) {
        Device->waitIdle();
    }
    Slots.clear();
    Swapchain.reset();
    Queue.reset();
    Device.reset();
    Rhi.reset();
}

std::optional<RhiSystem::FrameSlot> RhiSystem::beginFrame() {
    if (!Device || !Swapchain) {
        return std::nullopt;
    }
    // 回收已完成任务中归还的列表
    RhiThread::FrameSubmit Released;
    while (SubmitThread.tryReclaim(Released)) {
        if (!Slots[Released.Slot].List) {
            Slots[Released.Slot].List = std::move(Released.List);
        }
    }

    const uint32_t Index = static_cast<uint32_t>(FrameIndex % FramesInFlight);
    auto &Slot = Slots[Index];

    // ① 提交确认栅栏: 确保该槽位上一轮提交已由 RhiThread 执行 —— 之后主线程
    //    对 fence 的 wait/reset 才不会与 vkQueueSubmit 构成跨线程使用冲突
    SubmitThread.waitSlotCommitted(Index);
    SubmitThread.clearSlotCommitted(Index);

    // ② 等待该槽位上一帧 GPU 完成: 保证命令列表可复用
    if (!Slot.Fence->wait(rhi::InfiniteTimeout)) {
        return std::nullopt;   // 设备丢失等
    }
    Slot.Fence->reset();
    if (!Slot.List) {
        return std::nullopt;   // 列表尚未归还(不应发生, 防御)
    }

    const auto Acquired = Swapchain->acquireNextImage(Slot.ImageAvailable, {}, rhi::InfiniteTimeout);
    if (Acquired.Status == rhi::EAcquireStatus::OutOfDate ||
        Acquired.Status == rhi::EAcquireStatus::SurfaceLost) {
        return std::nullopt;   // 主循环经 onResize 重建
    }
    if (Acquired.Status != rhi::EAcquireStatus::Success &&
        Acquired.Status != rhi::EAcquireStatus::Suboptimal) {
        return std::nullopt;
    }
    ++FrameIndex;
    return FrameSlot{ Index, Acquired.ImageIndex, Acquired.Generation };
}

std::shared_ptr<RCommandList> RhiSystem::commandList(uint32_t Slot) const {
    if (Slot >= Slots.size()) {
        return {};
    }
    return Slots[Slot].List;
}

void RhiSystem::submitFrame(FrameSlot InSlot) {
    if (!Device || InSlot.Index >= Slots.size()) {
        return;
    }
    auto &Slot = Slots[InSlot.Index];
    if (!Slot.List) {
        return;
    }
    RhiThread::FrameSubmit Task;
    Task.Slot = InSlot.Index;
    Task.ImageIndex = InSlot.ImageIndex;
    Task.Generation = InSlot.Generation;
    Task.WaitSemaphore = Slot.ImageAvailable;
    Task.SignalSemaphore = Slot.RenderFinished;
    Task.Fence = Slot.Fence;
    Task.List = std::move(Slot.List);        // 槽位交出所有权(move, 零原子)
    SubmitThread.submitFrame(std::move(Task));
}

void RhiSystem::onResize(uint32_t Width, uint32_t Height) {
    if (!Swapchain || Width == 0 || Height == 0) {
        return;
    }
    try {
        Device->waitIdle();
        Swapchain->recreate(Width, Height);
    } catch (const std::exception &Error) {
        std::fprintf(stderr, "[rhi] 交换链重建失败: %s\n", Error.what());
    }
}

} // namespace pictor::rhi
