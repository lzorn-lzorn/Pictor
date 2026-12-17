// VulkanFeatures.hpp — "版本 + 扩展 + 特性"的集中协商器.
//
// 以 Vulkan 1.0 为基线: 每个增强特性按"核心版本 ≥N 或同名扩展"探测,
// 探测不到则能力位保持 false、上层继续走 1.0 基线路径 —— 不存在"必需特性
// 缺失即失败"的分支; 对外只报告"实际通过 vkCreateDevice 启用"的能力位。
//
// 线程约定: 一个 VulkanFeatureSet 实例只在设备创建阶段单线程使用, 之后只读.

#pragma once
// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif


#include <vulkan/vulkan_raii.hpp>

#include <cstdint>
#include <vector>

#include "Rhi.hpp"

namespace pictor::rhi {

class VulkanFeatureSet final {
public:
    // 探测物理设备能力(apiVersion / 扩展 / 特性查询链), 并计算启用位.
    void detect(const vk::raii::PhysicalDevice &PhysicalDevice);

    // 生成 vkCreateDevice 的启用扩展列表(交换链恒在首位).
    [[nodiscard]] std::vector<const char *> buildEnabledExtensions() const;

    // 1.0 核心特性子集(精选清单 ∪ 必备项), 只含真正启用位.
    [[nodiscard]] vk::PhysicalDeviceFeatures buildCoreFeatures() const;

    // vkCreateDevice 的 pNext 特性链头; 未 detect() 时为 nullptr.
    [[nodiscard]] const void *buildFeatureChainHead() const noexcept { return FeatureChainHead; }

    // 把"实际启用"的能力位回写.
    void writeBackTo(DeviceFeatures &Features, BackendCapabilities &Capabilities) const;

    // ---- 查询 ----
    [[nodiscard]] uint32_t getDeviceApiVersion() const noexcept { return DeviceApiVersion; }
    [[nodiscard]] bool isDynamicRenderingEnabled() const noexcept { return EnableDynamicRendering; }
    [[nodiscard]] bool isSynchronization2Enabled() const noexcept { return EnableSynchronization2; }
    [[nodiscard]] bool isTimelineSemaphoreEnabled() const noexcept { return EnableTimelineSemaphore; }
    [[nodiscard]] bool isDescriptorIndexingEnabled() const noexcept { return EnableDescriptorIndexing; }
    [[nodiscard]] bool isMeshShaderEnabled() const noexcept { return EnableMeshShader; }
    [[nodiscard]] bool isExtendedDynamicStateEnabled() const noexcept { return EnableExtendedDynamicState; }
    [[nodiscard]] bool isExtendedDynamicState2Enabled() const noexcept { return EnableExtendedDynamicState2; }
    [[nodiscard]] bool isVertexInputDynamicEnabled() const noexcept { return EnableVertexInputDynamic; }
    [[nodiscard]] bool isAccelerationStructureEnabled() const noexcept { return EnableAccelerationStructure; }
    [[nodiscard]] bool isRayTracingPipelineEnabled() const noexcept { return EnableRayTracingPipeline; }
    [[nodiscard]] bool isRayQueryEnabled() const noexcept { return EnableRayQuery; }
    [[nodiscard]] bool isHdrMetadataEnabled() const noexcept { return EnableHdrMetadata; }
    [[nodiscard]] bool hasExtension(const char *Name) const noexcept;

private:
    void buildFeatureChain();

    // ---- 探测输入 ----
    uint32_t DeviceApiVersion{VK_API_VERSION_1_0};
    std::vector<vk::ExtensionProperties> AvailableExtensions{};
    bool HasProps2{false};

    // ---- 启用状态 ----
    bool EnableDynamicRendering{false};
    bool EnableSynchronization2{false};
    bool EnableTimelineSemaphore{false};
    bool EnableDescriptorIndexing{false};
    bool EnableMultiview{false};
    bool EnableMeshShader{false};
    bool EnableExtendedDynamicState{false};
    bool EnableExtendedDynamicState2{false};
    bool EnableVertexInputDynamic{false};
    bool EnableAccelerationStructure{false};
    bool EnableRayTracingPipeline{false};
    bool EnableRayQuery{false};
    bool EnableHdrMetadata{false};

    // ---- 1.0 核心特性(查询结果) ----
    vk::PhysicalDeviceFeatures CoreSupported{};

    // ---- 启用特性结构(内部存储, 供 pNext 链引用) ----
    vk::PhysicalDeviceVulkan11Features   F11{};
    vk::PhysicalDeviceVulkan12Features   F12{};
    vk::PhysicalDeviceVulkan13Features   F13{};
    vk::PhysicalDeviceMultiviewFeatures  FMultiview{};
    vk::PhysicalDeviceDynamicRenderingFeatures    FDynamicRendering{};
    vk::PhysicalDeviceSynchronization2Features    FSynchronization2{};
    vk::PhysicalDeviceTimelineSemaphoreFeatures   FTimelineSemaphore{};
    vk::PhysicalDeviceDescriptorIndexingFeatures  FDescriptorIndexing{};
    vk::PhysicalDeviceMeshShaderFeaturesEXT       FMeshShader{};
    vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT  FExtendedDynamicState{};
    vk::PhysicalDeviceExtendedDynamicState2FeaturesEXT FExtendedDynamicState2{};
    vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT FVertexInputDynamic{};
    vk::PhysicalDeviceAccelerationStructureFeaturesKHR   FAccelerationStructure{};
    vk::PhysicalDeviceRayTracingPipelineFeaturesKHR      FRayTracingPipeline{};
    vk::PhysicalDeviceRayQueryFeaturesKHR                FRayQuery{};

    const void *FeatureChainHead{nullptr};
};

} // namespace pictor::rhi
