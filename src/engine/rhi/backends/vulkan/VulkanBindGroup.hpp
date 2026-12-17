// VulkanBindGroup.hpp — 绑定组布局/绑定组创建入口(实现在 VulkanBindGroup.cpp).

#pragma once

#include <memory>

#include "Rhi.hpp"

namespace pictor::rhi {

class VulkanDevice;

[[nodiscard]] std::shared_ptr<RBindGroupLayout> createVulkanBindGroupLayout(
    VulkanDevice &Device, const BindGroupLayoutDescriptor &Desc);

[[nodiscard]] std::shared_ptr<RBindGroup> createVulkanBindGroup(
    VulkanDevice &Device, const BindGroupDescriptor &Desc);

} // namespace pictor::rhi
