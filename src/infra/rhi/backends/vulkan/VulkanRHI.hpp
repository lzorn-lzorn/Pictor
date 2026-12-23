// VulkanRHI.hpp — Vulkan 后端入口: 实例 / 表面(代际)/ 适配器枚举与评分 / 设备创建.
//
// 所有权根在 VulkanContext(Instance/PhysicalDevice/Device/Surface 共享);
// 特性协商在 VulkanFeatureSet; 本类只负责编排.

#pragma once

// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif

// CAMetalLayer 声明来自 vulkan_metal.h(beta 头, vulkan.hpp 不自动引入),
// 必须先于 vulkan.hpp 出现 —— 其 Metal 分支的包装结构引用该类型;
// vulkan_metal.h 自身不引入 C 核心类型, 故先包含 vulkan.h.
#if defined(VK_USE_PLATFORM_METAL_EXT)
#    include <vulkan/vulkan.h>
#    include <vulkan/vulkan_metal.h>
#endif

#include <vulkan/vulkan_raii.hpp>

#include <cstdint>
#include <memory>
#include <vector>

#include "Rhi.hpp"
#include "VulkanContext.hpp"

namespace pictor::rhi {

class VulkanDevice;

// 生命周期契约: RHI(含 Context)必须比由它创建的 Device 活得久.
class VulkanRHI final : public IRHI {
public:
    // RequestedApiVersion == 0 时自动取 min(驱动版本, 1.3); 显式值用于强制基线(如 1.0 回归).
    explicit VulkanRHI(uint32_t RequestedApiVersion = 0);
    ~VulkanRHI() override;

    VulkanRHI(const VulkanRHI &) = delete;
    VulkanRHI &operator=(const VulkanRHI &) = delete;

    void initialize(const void *NativeWindowHandle) override;   // 失败抛 std::runtime_error
    [[nodiscard]] bool isInitialized() const noexcept override { return Initialized; }
    [[nodiscard]] ESupportedBackendAPI getBackendAPI() const override { return ESupportedBackendAPI::Vulkan; }
    [[nodiscard]] uint32_t getBackendVersion() const override { return BackendVersion; }
    [[nodiscard]] std::span<const AdapterInfo> getAdapters() const override { return Adapters; }
    // 评审修复: 评分推荐暴露给 RhiSystem(此前评分只记录不消费, 双 GPU
    // 笔记本可能固定选 0 号集显); 覆盖 IRHI 默认实现。
    [[nodiscard]] uint32_t getRecommendedAdapterIndex() const noexcept override { return RecommendedAdapter; }
    std::shared_ptr<RDevice> createDevice(uint32_t AdapterIndex, const DeviceRequirements &Requirements = {}) override;
    bool recoverSurface(const void *NativeWindowHandle) override;

    // ---- 内部 ----
    [[nodiscard]] VulkanContextPtr context() noexcept { return Context; }
    [[nodiscard]] const VulkanContextPtr &context() const noexcept { return Context; }
    [[nodiscard]] uint32_t apiVersion() const noexcept { return ApiVersion; }

private:
    void createInstance();
    void createSurface(const void *NativeWindowHandle);
    void enumerateAdapters();
    [[nodiscard]] static int scoreDevice(const vk::raii::PhysicalDevice &PD);

    uint32_t RequestedVersion = 0;
    uint32_t ApiVersion = VK_API_VERSION_1_0;   // 实际实例版本(≤ 驱动, 上限 1.3)
    uint32_t BackendVersion = 100;              // 100/110/120/130 = Vulkan 1.0/1.1/1.2/1.3
    bool     Initialized = false;
    uint32_t RecommendedAdapter = 0;

    VulkanContextPtr Context{std::make_shared<VulkanContext>()};
    std::unique_ptr<vk::raii::DebugUtilsMessengerEXT> Messenger;
    std::vector<AdapterInfo> Adapters;
};

} // namespace pictor::rhi
