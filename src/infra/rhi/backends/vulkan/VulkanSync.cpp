// VulkanSync.cpp — Fence / 时间线信号量 / 查询池 / 提交跟踪队列.

#include "VulkanSync.hpp"
#include "VulkanCommandList.hpp"
#include "VulkanDevice.hpp"
#include "VulkanSwapchain.hpp"
#include "VulkanWSI.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

// ===========================================================================
// VulkanFence
// ===========================================================================

VulkanFence::VulkanFence(VulkanDevice *InDevice, bool Signaled) : Device(InDevice) {
    vk::FenceCreateInfo Info(Signaled ? vk::FenceCreateFlagBits::eSignaled : vk::FenceCreateFlags{});
    Handle = Device->handle().createFence(Info);
}

RDevice &VulkanFence::getDevice() const noexcept {
    return *Device;
}

bool VulkanFence::isSignaled() const {
    return Device->handle().waitForFences(vk::ArrayProxy<const vk::Fence>(*Handle), VK_TRUE, 0) == vk::Result::eSuccess;
}

bool VulkanFence::wait(uint64_t TimeoutNanoseconds) {
    try {
        return Device->handle().waitForFences(vk::ArrayProxy<const vk::Fence>(*Handle), VK_TRUE,
                                              TimeoutNanoseconds) == vk::Result::eSuccess;
    } catch (const vk::DeviceLostError &) {
        Device->markDeviceLost();
        return false;
    } catch (const vk::SystemError &Error) {
        if (Error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost)) {
            Device->markDeviceLost();
        }
        return false;
    }
}

void VulkanFence::reset() {
    Device->handle().resetFences(vk::ArrayProxy<const vk::Fence>(*Handle));
}

void *VulkanFence::getNativeHandle() const noexcept {
    return toVoidHandle(static_cast<VkFence>(*Handle));
}

// ===========================================================================
// VulkanEvent
// ===========================================================================

VulkanEvent::VulkanEvent(VulkanDevice *InDevice) : Device(InDevice) {
    Handle = Device->handle().createEvent({});
}

RDevice &VulkanEvent::getDevice() const noexcept {
    return *Device;
}

void *VulkanEvent::getNativeHandle() const noexcept {
    return toVoidHandle(static_cast<VkEvent>(*Handle));
}

// ===========================================================================
// VulkanSemaphore(二元 + 时间线统一)
// ===========================================================================

VulkanSemaphore::VulkanSemaphore(VulkanDevice *InDevice, bool InTimeline, uint64_t InitialValue)
    : Device(InDevice), Timeline(InTimeline) {
    vk::SemaphoreTypeCreateInfo TypeInfo{};
    if (Timeline) {
        TypeInfo.setSemaphoreType(vk::SemaphoreType::eTimeline).setInitialValue(InitialValue);
    }
    vk::SemaphoreCreateInfo Info{};
    if (Timeline) {
        Info.setPNext(&TypeInfo);
    }
    Handle = Device->handle().createSemaphore(Info);
}

RDevice &VulkanSemaphore::getDevice() const noexcept {
    return *Device;
}

void *VulkanSemaphore::getNativeHandle() const noexcept {
    return toVoidHandle(static_cast<VkSemaphore>(*Handle));
}

uint64_t VulkanSemaphore::getCompletedValue() const {
    if (!Timeline) {
        throw std::logic_error("getCompletedValue: 二元信号量不支持时间线操作");
    }
    const auto Fn = Device->handle().getProcAddr("vkGetSemaphoreCounterValue");
    if (!Fn) {
        throw std::runtime_error("getCompletedValue: 驱动缺少 vkGetSemaphoreCounterValue");
    }
    auto GetFn = reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(Fn);
    uint64_t Value = 0;
    const VkResult Result = GetFn(static_cast<VkDevice>(*Device->handle()),
                                   static_cast<VkSemaphore>(*Handle), &Value);
    if (Result != VK_SUCCESS) {
        throw std::runtime_error("getCompletedValue: 查询失败");
    }
    return Value;
}

void VulkanSemaphore::signal(uint64_t Value) {
    if (!Timeline) {
        throw std::logic_error("signal: 二元信号量不支持 CPU 侧 signal");
    }
    vk::SemaphoreSignalInfo Info(*Handle, Value);
    Device->handle().signalSemaphore(Info);
}

bool VulkanSemaphore::wait(uint64_t Value, uint64_t TimeoutNanoseconds) {
    if (!Timeline) {
        throw std::logic_error("wait: 二元信号量不支持 CPU 侧 wait");
    }
    vk::SemaphoreWaitInfo Info({}, vk::ArrayProxyNoTemporaries<const vk::Semaphore>(*Handle),
                               vk::ArrayProxyNoTemporaries<const uint64_t>(Value));
    const vk::Result Result = Device->handle().waitSemaphores(Info, TimeoutNanoseconds);
    if (Result == vk::Result::eSuccess) {
        return true;
    }
    if (Result == vk::Result::eTimeout) {
        return false;
    }
    if (Result == vk::Result::eErrorDeviceLost) {
        Device->markDeviceLost();
    }
    return false;
}

// ===========================================================================
// VulkanQueryPool
// ===========================================================================

VulkanQueryPool::VulkanQueryPool(VulkanDevice *InDevice, const QueryPoolDescriptor &InDesc)
    : Device(InDevice), Desc(InDesc) {
    vk::QueryPoolCreateInfo Info({}, toVkQueryType(Desc.Type), Desc.Count,
                                 toVkPipelineStatistics(Desc.Statistics));
    Handle = Device->handle().createQueryPool(Info);
}

RDevice &VulkanQueryPool::getDevice() const noexcept {
    return *Device;
}

bool VulkanQueryPool::getResults(uint32_t First, uint32_t Count, std::span<uint64_t> Results, bool Wait) const {
    if (Count > Results.size()) {
        return false;
    }
    vk::QueryResultFlags Flags = vk::QueryResultFlagBits::e64;
    if (Wait) {
        Flags |= vk::QueryResultFlagBits::eWait;
    }
    const auto Data = Handle.getResults<uint64_t>(First, Count, Count * sizeof(uint64_t), sizeof(uint64_t), Flags);
    if (Data.result != vk::Result::eSuccess) {
        return false;
    }
    std::copy(Data.value.begin(), Data.value.end(), Results.begin());
    return true;
}

void *VulkanQueryPool::getNativeHandle() const noexcept {
    return toVoidHandle(static_cast<VkQueryPool>(*Handle));
}

// ===========================================================================
// VulkanQueue(提交跟踪)
// ===========================================================================

VulkanQueue::VulkanQueue(VulkanDevice *InDevice, ECommandQueueType InType, uint32_t InFamily)
    : Device(InDevice), Type(InType), Family(InFamily) {
    Handle = Device->handle().getQueue(Family, 0);
}

RDevice &VulkanQueue::getDevice() const noexcept {
    return *Device;
}

void VulkanQueue::complete(PendingSubmission &Submission) noexcept {
    for (auto &List : Submission.CommandLists) {
        static_cast<VulkanCommandList *>(List.get())->markComplete();
    }
    Submission.CommandLists.clear();
    Submission.ExternalFence.reset();
}

void VulkanQueue::collectCompleted() {
    std::vector<PendingSubmission> Done;
    {
        std::lock_guard Lock(Mutex);
        for (auto It = Pending.begin(); It != Pending.end();) {
            const vk::Fence Fence = It->ExternalFence ? static_cast<VulkanFence *>(It->ExternalFence.get())->vkFence()
                                                      : *It->InternalFence;
            if (!Fence || Device->handle().waitForFences(vk::ArrayProxy<const vk::Fence>(Fence), VK_TRUE, 0) == vk::Result::eSuccess) {
                Done.push_back(std::move(*It));
                It = Pending.erase(It);
            } else {
                ++It;
            }
        }
    }
    // 锁外析构(列表析构可能触发引擎回调/延迟释放)
    for (auto &Submission : Done) {
        complete(Submission);
    }
}

void VulkanQueue::submit(const QueueSubmitDescriptor &Desc) {
    if (Device->context()->isDeviceLost()) {
        throw std::runtime_error("VulkanQueue::submit: 设备已丢失");
    }
    // vkQueueSubmit 需要外部同步: 提交过程全程持锁, 完成后解锁再回收
    std::unique_lock<std::mutex> Lock(Mutex);

    // 校验 + 收集原始句柄(裸指针热路径: 此处是每提交一次, 非每 draw)
    std::vector<vk::Semaphore> WaitSemaphores;
    std::vector<vk::PipelineStageFlags2> WaitStages;
    std::vector<uint64_t> WaitValues;
    std::vector<vk::Semaphore> SignalSemaphores;
    std::vector<uint64_t> SignalValues;
    std::vector<std::shared_ptr<RCommandList>> Lists;
    WaitSemaphores.reserve(Desc.Waits.size());
    WaitStages.reserve(Desc.Waits.size());
    WaitValues.reserve(Desc.Waits.size());
    SignalSemaphores.reserve(Desc.Signals.size());
    SignalValues.reserve(Desc.Signals.size());
    Lists.reserve(Desc.CommandLists.size());

    const bool HasWaitValues = !Desc.WaitValues.empty();
    const bool HasSignalValues = !Desc.SignalValues.empty();
    std::vector<uint8_t> TimelineWaits;   // 与 WaitSemaphores 并行(评审修复: 1.0 回退路径用)
    TimelineWaits.reserve(Desc.Waits.size());
    for (size_t I = 0; I < Desc.Waits.size(); ++I) {
        const auto &W = Desc.Waits[I];
        auto *Semaphore = static_cast<VulkanSemaphore *>(W.Semaphore.get());
        if (&Semaphore->getDevice() != Device) {
            throw std::invalid_argument("VulkanQueue::submit: 等待信号量属于其他设备");
        }
        WaitSemaphores.push_back(Semaphore->vkSemaphore());
        if (Semaphore->isTimeline()) {
            WaitStages.emplace_back(vk::PipelineStageFlagBits2::eNone);   // 时间线等待阶段必须为 NONE
            TimelineWaits.push_back(1);
            WaitValues.push_back(HasWaitValues && I < Desc.WaitValues.size() ? Desc.WaitValues[I] : 0);
        } else {
            WaitStages.emplace_back(static_cast<uint32_t>(toVkPipelineStages(W.WaitStage)));
            TimelineWaits.push_back(0);
            WaitValues.push_back(0);
        }
    }
    for (size_t I = 0; I < Desc.Signals.size(); ++I) {
        const auto &S = Desc.Signals[I];
        auto *Semaphore = static_cast<VulkanSemaphore *>(S.get());
        if (&Semaphore->getDevice() != Device) {
            throw std::invalid_argument("VulkanQueue::submit: 信号信号量属于其他设备");
        }
        SignalSemaphores.push_back(Semaphore->vkSemaphore());
        SignalValues.push_back(Semaphore->isTimeline() && HasSignalValues && I < Desc.SignalValues.size()
                                   ? Desc.SignalValues[I] : 0);
    }
    for (const auto &List : Desc.CommandLists) {
        auto *VL = static_cast<VulkanCommandList *>(List.get());
        if (VL->getState() != ECommandListState::Executable) {
            throw std::logic_error("VulkanQueue::submit: 命令列表未处于 Executable 状态");
        }
        if (VL->getLevel() != ECommandListLevel::Primary) {
            throw std::logic_error("VulkanQueue::submit: 只能提交一级命令列表");
        }
        Lists.push_back(List);   // 每提交一次引用计数(低频)
    }

    // 提交(sync2 优先, 1.0 回退)
    vk::raii::Fence InternalFence{nullptr};
    vk::Fence SubmitFence = Desc.Fence ? static_cast<VulkanFence *>(Desc.Fence.get())->vkFence() : vk::Fence{};
    if (!Desc.Fence) {
        InternalFence = Device->handle().createFence({});
        SubmitFence = *InternalFence;
    }

    const bool UseSync2 = Device->capabilities().Synchronization2;
    std::vector<vk::SemaphoreSubmitInfo> WaitInfos;
    std::vector<vk::SemaphoreSubmitInfo> SignalInfos;
    std::vector<vk::CommandBufferSubmitInfo> CommandInfos;
    if (UseSync2) {
        WaitInfos.reserve(WaitSemaphores.size());
        for (size_t I = 0; I < WaitSemaphores.size(); ++I) {
            WaitInfos.emplace_back(WaitSemaphores[I], WaitValues[I], WaitStages[I]);
        }
        SignalInfos.reserve(SignalSemaphores.size());
        for (size_t I = 0; I < SignalSemaphores.size(); ++I) {
            SignalInfos.emplace_back(SignalSemaphores[I], SignalValues[I],
                                     vk::PipelineStageFlags2{ vk::PipelineStageFlagBits2::eAllCommands });
        }
        CommandInfos.reserve(Lists.size());
        for (const auto &List : Lists) {
            CommandInfos.emplace_back(static_cast<VulkanCommandList *>(List.get())->vkCommandBuffer());
        }
        vk::SubmitInfo2 Info({}, WaitInfos, CommandInfos, SignalInfos);
        Handle.submit2(vk::ArrayProxy<const vk::SubmitInfo2>(Info), SubmitFence);
    } else {
        std::vector<vk::CommandBuffer> CommandBuffers;
        CommandBuffers.reserve(Lists.size());
        for (const auto &List : Lists) {
            CommandBuffers.push_back(static_cast<VulkanCommandList *>(List.get())->vkCommandBuffer());
        }
        std::vector<vk::PipelineStageFlags> LegacyStages;
        LegacyStages.reserve(WaitStages.size());
        for (size_t I = 0; I < WaitStages.size(); ++I) {
            // 评审修复: 1.0 提交路径的时间线等待阶段此前为 0(NONE 直接截断)
            // → 违反 VUID-vkQueueSubmit-pWaitDstStageMask-00068; 时间线等待
            // 用 ALL_COMMANDS, 二元信号量取低 32 位阶段掩码。
            if (TimelineWaits[I]) {
                LegacyStages.push_back(vk::PipelineStageFlagBits::eAllCommands);
            } else {
                LegacyStages.push_back(
                    vk::PipelineStageFlags(static_cast<VkPipelineStageFlags2>(WaitStages[I])));
            }
        }
        vk::SubmitInfo Info(WaitSemaphores, LegacyStages, CommandBuffers, SignalSemaphores);
        vk::TimelineSemaphoreSubmitInfo TimelineInfo{};
        const bool AnyTimeline = std::any_of(WaitValues.begin(), WaitValues.end(), [](uint64_t V) { return V != 0; }) ||
                                 std::any_of(SignalValues.begin(), SignalValues.end(), [](uint64_t V) { return V != 0; });
        // 1.0 路径的时间线信号量依赖 KHR_timeline_semaphore(已在特性协商中启用)
        if (AnyTimeline) {
            TimelineInfo.setWaitSemaphoreValues(WaitValues).setSignalSemaphoreValues(SignalValues);
            Info.setPNext(&TimelineInfo);
        }
        Handle.submit(vk::ArrayProxy<const vk::SubmitInfo>(Info), SubmitFence);
    }

    // 登记在途提交(持有引用直至完成)
    // 注意: 带外部 fence 的提交不进入 Pending 跟踪 —— 外部 fence 由引擎线程等待,
    // 队列侧再探测同一 fence 会与引擎的 wait 构成跨线程冲突(THREADING VUID).
    // 此类提交的列表复用由引擎的 fence 纪律保证(等待通过后 reset/begin).
    for (const auto &List : Lists) {
        static_cast<VulkanCommandList *>(List.get())->markSubmitted();
    }
    if (!Desc.Fence) {
        PendingSubmission Submission;
        Submission.InternalFence = std::move(InternalFence);
        Submission.CommandLists = std::move(Lists);
        Submission.WaitSemaphores = std::move(WaitSemaphores);
        Submission.WaitStages = std::move(WaitStages);
        Submission.WaitValues = std::move(WaitValues);
        Submission.SignalSemaphores = std::move(SignalSemaphores);
        Submission.SignalValues = std::move(SignalValues);
        Pending.push_back(std::move(Submission));
    }

    Lock.unlock();
    collectCompleted();   // 已释放锁, 内部可安全重入
}

EPresentStatus VulkanQueue::present(const PresentDescriptor &Desc) {
    // 评审修复: 单队列折叠模型下 presentKHR 与 vkQueueSubmit 作用于同一
    // VkQueue, 必须与提交互斥(外部同步)。此前无锁, 与并发提交构成
    // THREADING VUID 风险。
    std::lock_guard<std::mutex> Lock(Mutex);
    auto *Swapchain = static_cast<VulkanSwapchain *>(Desc.Swapchain.get());
    if (&Swapchain->getDevice() != Device) {
        throw std::invalid_argument("VulkanQueue::present: 交换链属于其他设备");
    }
    // 代际校验: 过期图像的呈现直接拒绝
    if (Desc.Generation != Swapchain->getGeneration()) {
        Swapchain->recordStatus(ESwapchainStatus::OutOfDate);
        return EPresentStatus::OutOfDate;
    }
    std::vector<vk::Semaphore> Waits;
    Waits.reserve(Desc.Waits.size());
    for (const auto &Wait : Desc.Waits) {
        auto *Semaphore = static_cast<VulkanSemaphore *>(Wait.get());
        if (Semaphore->isTimeline()) {
            throw std::invalid_argument("VulkanQueue::present: 呈现只能等待二元信号量");
        }
        Waits.push_back(Semaphore->vkSemaphore());
    }
    const std::array<vk::SwapchainKHR, 1> Swapchains{ Swapchain->vkSwapchain() };
    const std::array<uint32_t, 1> Indices{ Desc.ImageIndex };
    vk::PresentInfoKHR Info(Waits, Swapchains, Indices);
    vk::Result Result = vk::Result::eSuccess;
    try {
        Result = Device->presentQueue().queue().presentKHR(Info);
    } catch (const vk::DeviceLostError &) {
        Device->markDeviceLost();
        return EPresentStatus::DeviceLost;
    } catch (const vk::SystemError &Error) {
        Result = vulkan_wsi::resultFromSystemError(Error);
    }
    if (const auto Status = vulkan_wsi::mapStatus(Result)) {
        Swapchain->recordStatus(*Status);
    }
    if (const auto Status = vulkan_wsi::mapPresent(Result)) {
        return *Status;
    }
    return EPresentStatus::Success;
}

void VulkanQueue::poll() {
    if (Device->context()->isDeviceLost()) {
        return;
    }
    collectCompleted();
}

void VulkanQueue::waitIdle() {
    Handle.waitIdle();
    collectCompleted();
}

void *VulkanQueue::getNativeHandle() const noexcept {
    return toVoidHandle(static_cast<VkQueue>(*Handle));
}

} // namespace pictor::rhi
