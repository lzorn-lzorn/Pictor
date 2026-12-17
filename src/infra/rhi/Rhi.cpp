// Rhi.cpp — RHI 工厂: 后端实现在 rhi/backends/vulkan 下.

#include "Rhi.hpp"
#include "backends/vulkan/VulkanRHI.hpp"

namespace pictor::rhi {

std::unique_ptr<IRHI> CreateVulkanRHI() {
    // 0 = 自动取 min(驱动版本, 1.3): 1.0 基线 + 按能力渐进启用高级特性
    return std::make_unique<VulkanRHI>(0);
}

std::unique_ptr<IRHI> CreateVulkanRHI(uint32_t RequestedApiVersion) {
    return std::make_unique<VulkanRHI>(RequestedApiVersion);
}

}  // namespace pictor::rhi
