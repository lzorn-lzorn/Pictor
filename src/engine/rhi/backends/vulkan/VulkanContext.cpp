// VulkanContext.cpp — 所有权根析构顺序: Device → Surface → Instance.

#include "VulkanContext.hpp"

namespace pictor::rhi {

VulkanContext::~VulkanContext() {
    Device = nullptr;      // vkDestroyDevice(隐式等队列空闲)
    Surface.reset();       // vkDestroySurfaceKHR(须先于 Instance)
    Instance = nullptr;    // vkDestroyInstance
}

} // namespace pictor::rhi
