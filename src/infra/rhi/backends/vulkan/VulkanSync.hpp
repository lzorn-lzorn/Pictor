// VulkanSync.hpp — 同步原语: Fence / Semaphore(二元+时间线统一)/ QueryPool /
// Queue(提交跟踪 + 内建 fence + poll 回收).

#pragma once
// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif


#include <vulkan/vulkan_raii.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "Rhi.hpp"

namespace pictor::rhi {

class VulkanDevice;
class VulkanCommandList;

class VulkanFence final : public RFence {
public:
    VulkanFence(VulkanDevice *Device, bool Signaled);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] bool isSignaled() const override;
    [[nodiscard]] bool wait(uint64_t TimeoutNanoseconds = InfiniteTimeout) override;
    void reset() override;
    [[nodiscard]] void *getNativeHandle() const noexcept override;
    [[nodiscard]] vk::Fence vkFence() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;   // 裸指针: fence 由设备创建, 引擎保证设备长寿
    vk::raii::Fence Handle{nullptr};
};

class VulkanEvent final : public REvent {
public:
    explicit VulkanEvent(VulkanDevice *Device);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] void *getNativeHandle() const noexcept override;
    [[nodiscard]] vk::Event vkEvent() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    vk::raii::Event Handle{nullptr};
};

class VulkanSemaphore final : public RSemaphore {
public:
    VulkanSemaphore(VulkanDevice *Device, bool Timeline, uint64_t InitialValue);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] void *getNativeHandle() const noexcept override;
    [[nodiscard]] bool isTimeline() const noexcept override { return Timeline; }
    [[nodiscard]] uint64_t getCompletedValue() const override;
    void signal(uint64_t Value) override;
    [[nodiscard]] bool wait(uint64_t Value, uint64_t TimeoutNanoseconds = InfiniteTimeout) override;
    [[nodiscard]] vk::Semaphore vkSemaphore() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    bool Timeline = false;
    vk::raii::Semaphore Handle{nullptr};
};

class VulkanQueryPool final : public RQueryPool {
public:
    VulkanQueryPool(VulkanDevice *Device, const QueryPoolDescriptor &Desc);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const QueryPoolDescriptor &getDescriptor() const noexcept override { return Desc; }
    [[nodiscard]] bool getResults(uint32_t First, uint32_t Count,
                                  std::span<uint64_t> Results, bool Wait = false) const override;
    [[nodiscard]] void *getNativeHandle() const noexcept override;
    [[nodiscard]] vk::QueryPool vkPool() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    QueryPoolDescriptor Desc;
    vk::raii::QueryPool Handle{nullptr};
};

// 提交队列: 持有在途提交直至完成; 无外部 fence 时自建内部 fence;
// poll()/submit() 内增量回收并驱动命令列表状态闭环。
class VulkanQueue final : public RQueue {
public:
    VulkanQueue(VulkanDevice *Device, ECommandQueueType Type, uint32_t Family);

    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] ECommandQueueType getType() const noexcept override { return Type; }
    [[nodiscard]] uint32_t getFamilyIndex() const noexcept override { return Family; }
    void submit(const QueueSubmitDescriptor &Desc) override;
    [[nodiscard]] EPresentStatus present(const PresentDescriptor &Desc) override;
    // 增量回收已完成提交并解除命令列表 Pending 态
    void poll() override;
    void waitIdle() override;
    [[nodiscard]] void *getNativeHandle() const noexcept override;

    [[nodiscard]] vk::raii::Queue &queue() noexcept { return Handle; }

    // 独占队列窗口(defrag 等内部一次性提交): 全程持 Mutex, 回调获得原始队列
    // 引用 —— 与 submit() 串行化, 防止"拷贝完成 → 缓冲重绑"窗口内提交线程
    // 插入新的 vkQueueSubmit(其命令可能引用正被重绑的缓冲). 回调内等待 GPU
    // 时其他提交仅阻塞在本锁上; 队列侧从不在持锁状态下获取其他锁, 无死锁.
    template <typename Fn>
    void withExclusiveQueue(Fn &&Callback) {
        std::lock_guard Lock(Mutex);
        Callback(Handle);
    }

private:
    struct PendingSubmission {
        vk::raii::Fence InternalFence{nullptr};          // 无外部 fence 时自建
        std::shared_ptr<RFence> ExternalFence;
        std::vector<std::shared_ptr<RCommandList>> CommandLists;
        std::vector<vk::Semaphore> WaitSemaphores;       // 原始句柄(所有权由引擎/队列对象保证)
        std::vector<vk::PipelineStageFlags2> WaitStages;
        std::vector<uint64_t> WaitValues;                // 时间线等待值(非时间线 = 0)
        std::vector<vk::Semaphore> SignalSemaphores;
        std::vector<uint64_t> SignalValues;              // 时间线 signal 值
    };

    void collectCompleted();
    void complete(PendingSubmission &Submission) noexcept;

    VulkanDevice *Device = nullptr;
    ECommandQueueType Type{ECommandQueueType::Graphics};
    uint32_t Family = 0;
    vk::raii::Queue Handle{nullptr};
    std::mutex Mutex;
    std::vector<PendingSubmission> Pending;
};

} // namespace pictor::rhi
