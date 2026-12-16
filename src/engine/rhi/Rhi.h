// Rhi.h — Render Hardware Interface.
//
// Owns the complete Vulkan 1.0 backend (instance, surface, device, swapchain,
// graphics pipeline and per-frame sync) and draws a single colored triangle.
// Vulkan is consumed through the vulkan-hpp headers (vulkan.hpp /
// vulkan_raii.hpp); all objects are managed by the vk::raii RAII wrappers.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <infra/functions/Flag.hpp>
namespace pictor::rhi
{

using DeviceSizeType = uint64_t;
inline constexpr uint32_t QueueFamilyIgnored = ~0u;
inline constexpr uint32_t MaxColorAttachments = 8;      // @notice: 便携下限是 4, 以 limits 查询为准
inline constexpr uint32_t MaxVertexBindings = 16;
inline constexpr uint64_t InfiniteTimeout = std::numeric_limits<uint64_t>::max();

}  // namespace pictor::rhi
