// VulkanPipeline.hpp — 管线/布局/缓存创建入口(实现在 VulkanPipeline.cpp).

#pragma once

#include <memory>

#include "Rhi.hpp"

namespace pictor::rhi {

class VulkanDevice;

[[nodiscard]] std::shared_ptr<RPipelineLayout> createVulkanPipelineLayout(
    VulkanDevice &Device, const PipelineLayoutDescriptor &Desc);

[[nodiscard]] std::shared_ptr<RPipelineCache> createVulkanPipelineCache(
    VulkanDevice &Device, const PipelineCacheDescriptor &Desc);

[[nodiscard]] std::shared_ptr<RPipeline> createVulkanGraphicsPipeline(
    VulkanDevice &Device, const GraphicsPipelineDescriptor &Desc);

[[nodiscard]] std::shared_ptr<RPipeline> createVulkanComputePipeline(
    VulkanDevice &Device, const ComputePipelineDescriptor &Desc);

[[nodiscard]] std::shared_ptr<RPipeline> createVulkanRayTracingPipeline(
    VulkanDevice &Device, const RayTracingPipelineDescriptor &Desc);

} // namespace pictor::rhi
