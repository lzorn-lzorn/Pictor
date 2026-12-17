// VulkanWSI.hpp — WSI 错误码归一化(acquire / present / surface 状态).
//
// 所有 WSI 入口统一经这四个纯函数把 vk::Result 与 vk::SystemError 映射为
// RHI 枚举, 避免错误路径在各对象间漂移.

#pragma once

#include <vulkan/vulkan_raii.hpp>

#include <optional>

#include "Rhi.hpp"

namespace pictor::rhi::vulkan_wsi {

[[nodiscard]] inline std::optional<ESwapchainStatus> mapStatus(vk::Result Result) noexcept {
    switch (Result) {
        case vk::Result::eSuccess:              return ESwapchainStatus::Ready;
        case vk::Result::eErrorOutOfDateKHR:    return ESwapchainStatus::OutOfDate;
        case vk::Result::eErrorSurfaceLostKHR:  return ESwapchainStatus::SurfaceLost;
        case vk::Result::eErrorDeviceLost:      return ESwapchainStatus::DeviceLost;
        default:                                return std::nullopt;
    }
}

[[nodiscard]] inline std::optional<EAcquireStatus> mapAcquire(vk::Result Result) noexcept {
    switch (Result) {
        case vk::Result::eSuccess:              return EAcquireStatus::Success;
        case vk::Result::eSuboptimalKHR:        return EAcquireStatus::Suboptimal;
        case vk::Result::eTimeout:
        case vk::Result::eNotReady:             return EAcquireStatus::NotReady;
        case vk::Result::eErrorOutOfDateKHR:    return EAcquireStatus::OutOfDate;
        case vk::Result::eErrorSurfaceLostKHR:  return EAcquireStatus::SurfaceLost;
        case vk::Result::eErrorDeviceLost:      return EAcquireStatus::DeviceLost;
        default:                                return std::nullopt;
    }
}

[[nodiscard]] inline std::optional<EPresentStatus> mapPresent(vk::Result Result) noexcept {
    switch (Result) {
        case vk::Result::eSuccess:              return EPresentStatus::Success;
        case vk::Result::eSuboptimalKHR:        return EPresentStatus::Suboptimal;
        case vk::Result::eErrorOutOfDateKHR:    return EPresentStatus::OutOfDate;
        case vk::Result::eErrorSurfaceLostKHR:  return EPresentStatus::SurfaceLost;
        case vk::Result::eErrorDeviceLost:      return EPresentStatus::DeviceLost;
        default:                                return std::nullopt;
    }
}

// 从 vk::SystemError 提取 vk::Result(默认按未知失败处理)
[[nodiscard]] inline vk::Result resultFromSystemError(const vk::SystemError &Error) noexcept {
    const int Code = Error.code().value();
    if (Code == static_cast<int>(vk::Result::eErrorOutOfDateKHR)) return vk::Result::eErrorOutOfDateKHR;
    if (Code == static_cast<int>(vk::Result::eErrorSurfaceLostKHR)) return vk::Result::eErrorSurfaceLostKHR;
    if (Code == static_cast<int>(vk::Result::eErrorDeviceLost)) return vk::Result::eErrorDeviceLost;
    if (Code == static_cast<int>(vk::Result::eSuboptimalKHR)) return vk::Result::eSuboptimalKHR;
    if (Code == static_cast<int>(vk::Result::eTimeout)) return vk::Result::eTimeout;
    return vk::Result::eErrorUnknown;
}

} // namespace pictor::rhi::vulkan_wsi
