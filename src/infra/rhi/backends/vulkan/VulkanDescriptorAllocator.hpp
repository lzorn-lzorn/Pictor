// VulkanDescriptorAllocator.hpp — 设备级描述符池页 arena.
//
// 池页由多个 BindGroup 共享(避免每分组一次原生池分配), 每页 64 组描述符集,
// 类型完备(11 种全建), 带 free + (可选)update-after-bind 标志; 已耗尽或
// 碎片化的页被跳过, 新页几何级增长。BindGroup 析构时把描述符集归还所属页。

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
#include <optional>
#include <vector>

#include "Rhi.hpp"

namespace pictor::rhi {

class VulkanDevice;

// 描述符集分配: Set 由本结构持有(RAII), 归还时 release 移交所有权
struct VulkanDescriptorAllocation final {
    vk::DescriptorPool Pool{nullptr};
    std::optional<vk::raii::DescriptorSet> Set;

    [[nodiscard]] vk::DescriptorSet vkSet() const noexcept { return Set ? *(*Set) : vk::DescriptorSet{}; }
};

class VulkanDescriptorAllocator final {
public:
    explicit VulkanDescriptorAllocator(VulkanDevice &Device) noexcept;
    ~VulkanDescriptorAllocator();

    VulkanDescriptorAllocator(const VulkanDescriptorAllocator &) = delete;
    VulkanDescriptorAllocator &operator=(const VulkanDescriptorAllocator &) = delete;

    // 分配一个描述符集; UpdateAfterBind 与普通池分离
    [[nodiscard]] VulkanDescriptorAllocation allocate(vk::DescriptorSetLayout Layout,
                                                      std::span<const BindGroupLayoutEntry> Entries,
                                                      uint32_t VariableArrayCount,
                                                      bool UpdateAfterBind);

    // 归还描述符集到所属池(RAII 析构即归还, 池带 eFreeDescriptorSet 标志)
    void release(VulkanDescriptorAllocation &Allocation) noexcept;

private:
    struct PoolPage {
        vk::raii::DescriptorPool Pool{nullptr};
        bool UpdateAfterBind = false;
    };

    [[nodiscard]] vk::raii::DescriptorPool createPool(std::span<const BindGroupLayoutEntry> Entries,
                                                      uint32_t VariableArrayCount, bool UpdateAfterBind) const;
    [[nodiscard]] std::optional<vk::raii::DescriptorSet> tryAllocate(vk::DescriptorPool Pool, vk::DescriptorSetLayout Layout,
                                                                     uint32_t VariableArrayCount) const;

    VulkanDevice *Device = nullptr;
    std::mutex Mutex;
    std::vector<PoolPage> Pools;
};

} // namespace pictor::rhi
