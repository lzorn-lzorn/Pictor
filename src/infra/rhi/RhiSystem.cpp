// RhiSystem.cpp — RHI 系统单例与提交线程实现.

#include <infra/rhi/RhiSystem.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>

namespace pictor::rhi {

// ===========================================================================
// RhiThread
// ===========================================================================

RhiThread::~RhiThread() {
    stop();
}

bool RhiThread::start(std::shared_ptr<RDevice> InDevice, std::shared_ptr<RQueue> InQueue,
                      std::shared_ptr<RSwapchain> InSwapchain, uint32_t SlotCount) {
    if (!InDevice || !InQueue || !InSwapchain || Worker.joinable()) {
        return false;
    }
    Device = std::move(InDevice);
    Queue = std::move(InQueue);
    Swapchain = std::move(InSwapchain);
    SlotCommitted.assign(SlotCount, 1);   // 首帧所有槽位视为"已提交"(无在途)
    AcquireOutcomes.assign(SlotCount, {});
    AcquireDone.assign(SlotCount, 0);
    ResizeDone = true;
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
    // 评审 2026-12-23 退出崩溃: Device 引用若不在此释放, VulkanDevice 会被
    // 本对象拖到进程退出(静态析构)才销毁 —— 彼时验证层/驱动的静态状态已
    // 拆除, vkFreeMemory 内部 std::mutex::lock 抛 EINVAL("Invalid argument")
    // → ~VulkanMemoryBlock 未捕获异常 → terminate(SIGABRT). 必须在
    // RhiSystem::shutdown(Device.reset 之前、各静态仍存活)释放.
    Device.reset();
}

void RhiThread::clearPending() noexcept {
    // 在途任务与归还队列中的命令列表/fence/信号量必须于设备与分发加载器
    // 销毁前析构 —— 否则它们会滞留到 RhiSystem 静态单例析构(进程退出末段),
    // 彼时加载器已销毁, 触发泄漏校验告警与 vulkan.hpp getVkHeaderVersion
    // 的 m_valid 断言. 调用方须保证 GPU 已静止(命令缓冲不得在执行中释放).
    std::lock_guard Lock(Mutex);
    Tasks.clear();
    Released.clear();
}

void RhiThread::submitFrame(FrameSubmit &&Submit) {
    Task Work;
    Work.Kind            = Task::EKind::Submit;
    Work.Slot            = Submit.Slot;
    Work.ImageIndex      = Submit.ImageIndex;
    Work.Generation      = Submit.Generation;
    Work.List            = std::move(Submit.List);
    Work.WaitSemaphore   = std::move(Submit.WaitSemaphore);
    Work.SignalSemaphore = std::move(Submit.SignalSemaphore);
    Work.Fence           = std::move(Submit.Fence);
    {
        std::lock_guard Lock(Mutex);
        if (Stopping) {
            return;
        }
        Tasks.push_back(std::move(Work));   // move 交接: 零引用计数原子
    }
    Pending.fetch_add(1, std::memory_order_relaxed);
    Condition.notify_one();
}

void RhiThread::enqueueAcquire(uint32_t Slot, std::shared_ptr<RSemaphore> ImageAvailable) {
    Task Work;
    Work.Kind          = Task::EKind::Acquire;
    Work.Slot          = Slot;
    Work.WaitSemaphore = std::move(ImageAvailable);
    {
        std::lock_guard Lock(Mutex);
        if (Stopping) {
            return;
        }
        AcquireDone[Slot] = 0;
        Tasks.push_back(std::move(Work));
    }
    Condition.notify_one();
}

RhiThread::AcquireOutcome RhiThread::waitAcquireResult(uint32_t Slot) {
    std::unique_lock Lock(Mutex);
    // 评审修复: 有界等待 —— 提交线程卡死(驱动/交换链异常)时调用方不得
    // 永久阻塞; 超时返回空结果, beginFrame 视为失败跳过本帧并重试。
    bool const Done = Condition.wait_for(Lock, std::chrono::seconds(5), [&] {
        return Stopping || Slot >= AcquireDone.size() || AcquireDone[Slot] != 0;
    });
    if (!Done) {
        std::fprintf(stderr, "[rhi] waitAcquireResult 超时(槽位 %u), 跳过本帧\n", Slot);
        return {};
    }
    if (Slot >= AcquireOutcomes.size()) {
        return {};
    }
    return AcquireOutcomes[Slot];
}

void RhiThread::enqueueResize(uint32_t Width, uint32_t Height) {
    Task Work;
    Work.Kind        = Task::EKind::Resize;
    Work.ResizeWidth = Width;
    Work.ResizeHeight = Height;
    {
        std::lock_guard Lock(Mutex);
        if (Stopping) {
            return;
        }
        ResizeDone = false;
        Tasks.push_back(std::move(Work));
    }
    Condition.notify_one();
}

void RhiThread::waitResizeDone() {
    std::unique_lock Lock(Mutex);
    Condition.wait(Lock, [&] { return Stopping || ResizeDone; });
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

bool RhiThread::waitSlotCommitted(uint32_t Slot) {
    std::unique_lock Lock(Mutex);
    // 评审修复: 有界等待(提交线程卡死防护), 超时返回 false 由调用方跳过
    // 本帧; 与 waitAcquireResult 同一超时口径。
    return Condition.wait_for(Lock, std::chrono::seconds(5), [&] {
        return Stopping || Slot >= SlotCommitted.size() || SlotCommitted[Slot] != 0;
    });
}

void RhiThread::run() noexcept {
    for (;;) {
        Task Work;
        {
            std::unique_lock Lock(Mutex);
            Condition.wait(Lock, [&] { return Stopping || !Tasks.empty(); });
            if (Stopping && Tasks.empty()) {
                break;
            }
            Work = std::move(Tasks.front());
            Tasks.pop_front();
        }
        switch (Work.Kind) {
            case Task::EKind::Acquire: {
                // acquire 与 present 同线程(MoltenVK 线程亲和约束); 阻塞上限
                // 为一个垂直同步周期, 不会拖停主线程事件泵.
                const auto Acquired = Swapchain->acquireNextImage(Work.WaitSemaphore, {}, rhi::InfiniteTimeout);
                {
                    std::lock_guard Lock(Mutex);
                    AcquireOutcomes[Work.Slot] = AcquireOutcome{
                        Acquired.Status, Acquired.ImageIndex, Acquired.Generation };
                    AcquireDone[Work.Slot] = 1;
                }
                Condition.notify_all();
                break;
            }
            case Task::EKind::Submit: {
                try {
                    // 提交: 等待图像可用 → 信号渲染完成; fence 由槽位持有(主线程侧等待)
                    std::array<rhi::SemaphoreWaitInfo, 1> Waits{
                        rhi::SemaphoreWaitInfo{ Work.WaitSemaphore, rhi::EShaderStage_t::Pixel } };
                    std::array<std::shared_ptr<rhi::RSemaphore>, 1> Signals{ Work.SignalSemaphore };
                    std::array<std::shared_ptr<rhi::RCommandList>, 1> Lists{ Work.List };
                    rhi::QueueSubmitDescriptor Submit;
                    Submit.Waits = Waits;
                    Submit.Signals = Signals;
                    Submit.CommandLists = Lists;
                    Submit.Fence = Work.Fence;   // GPU 完成信号(槽位 fence)
                    Queue->submit(Submit);
                } catch (const std::exception &Error) {
                    std::fprintf(stderr, "[rhi] 提交失败: %s\n", Error.what());
                }
                try {
                    // 呈现(等待渲染完成; 代际/过期由后端校验并置 OutOfDate 状态)
                    std::array<std::shared_ptr<rhi::RSemaphore>, 1> Waits{ Work.SignalSemaphore };
                    rhi::PresentDescriptor Present;
                    Present.Swapchain = Swapchain;
                    Present.ImageIndex = Work.ImageIndex;
                    Present.Generation = Work.Generation;
                    Present.Waits = Waits;
                    (void)Queue->present(Present);
                } catch (const std::exception &Error) {
                    std::fprintf(stderr, "[rhi] 呈现失败: %s\n", Error.what());
                }
                Pending.fetch_sub(1, std::memory_order_relaxed);
                {
                    std::lock_guard Lock(Mutex);
                    FrameSubmit ReleasedTask;
                    ReleasedTask.Slot = Work.Slot;
                    ReleasedTask.ImageIndex = Work.ImageIndex;
                    ReleasedTask.Generation = Work.Generation;
                    ReleasedTask.List = std::move(Work.List);
                    ReleasedTask.WaitSemaphore = std::move(Work.WaitSemaphore);
                    ReleasedTask.SignalSemaphore = std::move(Work.SignalSemaphore);
                    ReleasedTask.Fence = std::move(Work.Fence);
                    Released.push_back(std::move(ReleasedTask));   // 列表随任务归还(主线程回收)
                    if (Released.back().Slot < SlotCommitted.size()) {
                        SlotCommitted[Released.back().Slot] = 1;   // 提交确认: 该槽位 fence 已交给 vkQueueSubmit
                    }
                }
                Condition.notify_all();
                break;
            }
            case Task::EKind::Resize: {
                try {
                    // waitIdle 归一化到提交线程(评审 2026-12-23): 本线程是唯一
                    // 提交者, 任务顺序执行, 此刻无并发队列使用; 渲染线程直调
                    // Device->waitIdle 会与在途提交并发 → 校验层 THREADING ERROR.
                    Device->waitIdle();
                    Swapchain->recreate(Work.ResizeWidth, Work.ResizeHeight);
                } catch (const std::exception &Error) {
                    std::fprintf(stderr, "[rhi] 交换链重建失败: %s\n", Error.what());
                }
                {
                    std::lock_guard Lock(Mutex);
                    ResizeDone = true;
                }
                Condition.notify_all();
                break;
            }
        }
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

        // 引擎经适配器评分推荐选择设备(评审修复: 此前恒 createDevice(0),
        // 评分体系形同虚设 —— 双 GPU 笔记本可能选中集显); 推荐索引越界时
        // 回退 0。
        uint32_t AdapterIndex = Rhi->getRecommendedAdapterIndex();
        if (AdapterIndex >= Rhi->getAdapters().size()) {
            AdapterIndex = 0;
        }
        Device = Rhi->createDevice(AdapterIndex, {});
        if (!Device) {
            Rhi.reset();
            return false;
        }
        Queue = Device->getQueue(rhi::ECommandQueueType::Graphics);

        rhi::SwapchainDescriptor SwapDesc;
        SwapDesc.Width = Width;
        SwapDesc.Height = Height;
        SwapDesc.PreferredFormat = rhi::EFormat::BGRA8_sRGB;
        // Mailbox(不撕裂 + 非阻塞呈现)。曾试 Fifo 硬 vsync(2026-12-22):
        // kosmickrisp/Metal 驱动的 Fifo 呈现路径在每次 present 里做整集
        // 资源驻留协商(vk_common_QueueSubmit2 → IOGPUResourceSetPurgeable
        // 内核 trap), 代价随时间增长, 实测 60fps 数秒后崩坏到 1fps ——
        // 改用 Mailbox 呈现立即返回, 配合帧包环容量门控消除 churn.
        SwapDesc.PreferredPresentMode = rhi::EPresentMode::Mailbox;
        SwapDesc.MinImageCount = 3;   // 多帧在途 + Mailbox 需要 ≥ 槽位数 + 1
        Swapchain = Device->createSwapchain(SwapDesc);
        // 评审修复: 记录实际选中尺寸(surface caps 可能钳制请求尺寸), 而非
        // 请求值 —— 渲染目标/视口必须与交换链真实 extent 一致。
        SwapchainWidth = Swapchain->getDescriptor().Width;
        SwapchainHeight = Swapchain->getDescriptor().Height;

        // 帧槽位: 每槽独立 fence + acquire 完成信号量
        Slots.resize(FramesInFlight);
        for (auto &Slot : Slots) {
            Slot.Fence = Device->createFence(true);   // 首个槽位初始可用
            Slot.ImageAvailable = Device->createSemaphore();
            Slot.List = Device->createCommandList();
        }
        // 渲染完成信号量按交换链图像维度分配: 与图像索引一一对应, 避免
        // 槽位维度信号量在图像轮转下被"前一次呈现尚未消费"时重复置位.
        RenderFinishedByImage.resize(Swapchain->getImageCount());
        for (auto &Semaphore : RenderFinishedByImage) {
            Semaphore = Device->createSemaphore();
        }

        if (!SubmitThread.start(Device, Queue, Swapchain, FramesInFlight)) {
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
    // 顺序: 停提交线程(不再有新提交) → GPU 静止 → 清空提交线程在途队列
    // (此时释放命令列表等资源是安全的) → 释放槽位/交换链/设备.
    SubmitThread.stop();
    if (Device) {
        Device->waitIdle();
    }
    SubmitThread.clearPending();
    Slots.clear();
    RenderFinishedByImage.clear();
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
    if (!SubmitThread.waitSlotCommitted(Index)) {
        std::fprintf(stderr, "[rhi] 槽位 %u 提交确认超时, 跳过本帧\n", Index);
        return std::nullopt;
    }

    // ② 等待该槽位上一帧 GPU 完成: 保证命令列表可复用.
    //    失败路径(fence 超时/设备丢失)不得消费槽位: 保持标志与 fence 原状,
    //    下一轮 beginFrame 重试 —— 否则标志已被清掉而不再有新提交, 会在
    //    waitSlotCommitted 上永久阻塞(macOS MoltenVK 窗口刚显示时 acquire
    //    常返回 OutOfDate, 该路径必然会被走到, 原实现因此死锁).
    //    评审修复: fence 等待改有界超时(GPU 挂起时不再永久阻塞主/渲染线程;
    //    超时帧跳过, 下轮重试)。
    constexpr uint64_t SlotWaitTimeoutNs = 5'000'000'000ull;   // 5s
    if (!Slot.Fence->wait(SlotWaitTimeoutNs)) {
        std::fprintf(stderr, "[rhi] 槽位 %u fence 等待超时(可能 GPU 挂起), 跳过本帧\n", Index);
        return std::nullopt;
    }
    if (!Slot.List) {
        return std::nullopt;   // 列表尚未归还(防御; 保持槽位原状, 下轮重试)
    }

    // ②b 上一帧完成后把命令列表复位回 Initial: 提交完成后的缓冲处于未定义
    //    状态, 直接 vkBeginCommandBuffer 违反 VUID-vkBeginCommandBuffer-
    //    commandBuffer-00049(校验层报错; 驱动行为未定义 —— 曾导致槽位首次
    //    复用帧(第 3 帧)静默崩溃/挂起, 无任何异常可捕获). reset() 经
    //    Pool.reset()(vkResetCommandPool, 每列表独立池)把缓冲复位.
    Slot.List->reset();

    // ③ 请求 RhiThread 执行 acquire(与 present 同线程, 满足 MoltenVK 的
    //    交换链线程亲和约束; 主线程只等待结果, 不直接触碰交换链)
    SubmitThread.enqueueAcquire(Index, Slot.ImageAvailable);
    RhiThread::AcquireOutcome const Acquired = SubmitThread.waitAcquireResult(Index);
    if (Acquired.Status == rhi::EAcquireStatus::OutOfDate ||
        Acquired.Status == rhi::EAcquireStatus::SurfaceLost) {
        return std::nullopt;   // 主循环经 onResize 重建; 槽位未消费, 保持原状
    }
    if (Acquired.Status != rhi::EAcquireStatus::Success &&
        Acquired.Status != rhi::EAcquireStatus::Suboptimal) {
        return std::nullopt;
    }

    // ④ 槽位成功消费后才复位 fence 与提交确认标志:
    //    fence 复位供 RhiThread 下一轮 vkQueueSubmit 重新置位; 标志清掉后,
    //    下一轮 beginFrame 将等待本帧提交的确认.
    Slot.Fence->reset();
    SubmitThread.clearSlotCommitted(Index);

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
    // 渲染完成信号量取图像维度(该图像上次呈现已退休, 可安全重复置位)
    if (InSlot.ImageIndex < RenderFinishedByImage.size()) {
        Task.SignalSemaphore = RenderFinishedByImage[InSlot.ImageIndex];
    }
    Task.Fence = Slot.Fence;
    Task.List = std::move(Slot.List);        // 槽位交出所有权(move, 零原子)
    SubmitThread.submitFrame(std::move(Task));
}

void RhiSystem::waitForAllFrames() {
    if (!Device || !Swapchain) {
        return;
    }
    // 先确认该槽位上一轮提交已由 RhiThread 执行(提交 + 呈现完成), 再等待
    // 其 fence —— 与 beginFrame 的提交确认栅栏同一模式, 只等待 fence,
    // 不触碰队列对象, 因此可在 RhiThread 存活期间安全调用.
    for (uint32_t Index = 0; Index < Slots.size(); ++Index) {
        SubmitThread.waitSlotCommitted(Index);
        (void)Slots[Index].Fence->wait(rhi::InfiniteTimeout);
    }
}

void RhiSystem::onResize(uint32_t Width, uint32_t Height) {
    if (!Swapchain || Width == 0 || Height == 0) {
        return;
    }
    try {
        // 重建全流程归一化到提交线程(评审 2026-12-23): 渲染线程只投递并等
        // 结果 —— 此前直调 Device->waitIdle 与 RhiThread 在途提交并发使用
        // 队列, 触发校验层 vkDeviceWaitIdle / vkQueueSubmit2 THREADING ERROR
        // (waitIdle 内 defrag 的独占提交与帧提交锁不互斥, 见 Resize 任务).
        SubmitThread.enqueueResize(Width, Height);
        SubmitThread.waitResizeDone();
        // 评审修复: 实际选中尺寸以交换链为准(surface caps 钳制); 重建后图像
        // 数可能变化(驱动/呈现引擎重新选择) —— 渲染完成信号量按图像维度
        // 分配必须同步重建, 否则 submitFrame 以旧索引取空信号量, 提交崩溃。
        if (Swapchain->getImageCount() > 0) {
            SwapchainWidth = Swapchain->getDescriptor().Width;
            SwapchainHeight = Swapchain->getDescriptor().Height;
            RenderFinishedByImage.clear();
            RenderFinishedByImage.resize(Swapchain->getImageCount());
            for (auto &Semaphore : RenderFinishedByImage) {
                Semaphore = Device->createSemaphore();
            }
        }
    } catch (const std::exception &Error) {
        std::fprintf(stderr, "[rhi] 交换链重建失败: %s\n", Error.what());
    }
}

} // namespace pictor::rhi
