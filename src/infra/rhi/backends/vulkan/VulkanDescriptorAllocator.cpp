// VulkanDescriptorAllocator.cpp — 描述符池页 arena 实现.

#include "VulkanDescriptorAllocator.hpp"
#include "VulkanDevice.hpp"

#include <array>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

namespace {
constexpr uint32_t SetsPerPage = 64;
}

VulkanDescriptorAllocator::VulkanDescriptorAllocator(VulkanDevice &InDevice) noexcept : Device(&InDevice) {
}

VulkanDescriptorAllocator::~VulkanDescriptorAllocator() = default;

vk::raii::DescriptorPool VulkanDescriptorAllocator::createPool(std::span<const BindGroupLayoutEntry> Entries,
                                                               uint32_t VariableArrayCount,
                                                               bool UpdateAfterBind) const {
    // 类型完备: 11 种描述符类型全部建池(每页 64 组)
    const std::array<vk::DescriptorType, 11> AllTypes = {
        vk::DescriptorType::eSampler, vk::DescriptorType::eCombinedImageSampler,
        vk::DescriptorType::eSampledImage, vk::DescriptorType::eStorageImage,
        vk::DescriptorType::eUniformTexelBuffer, vk::DescriptorType::eStorageTexelBuffer,
        vk::DescriptorType::eUniformBuffer, vk::DescriptorType::eStorageBuffer,
        vk::DescriptorType::eUniformBufferDynamic, vk::DescriptorType::eStorageBufferDynamic,
        vk::DescriptorType::eInputAttachment,
    };
    // 每类型计数 = max(SetsPerPage, 布局请求数 × SetsPerPage)
    std::map<vk::DescriptorType, uint32_t> Counts;
    for (const vk::DescriptorType Type : AllTypes) {
        Counts[Type] = SetsPerPage;
    }
    for (const auto &Entry : Entries) {
        Counts[toVkDescriptorType(Entry.Type)] += Entry.ArrayCount * SetsPerPage;
    }
    std::vector<vk::DescriptorPoolSize> Sizes;
    Sizes.reserve(Counts.size());
    for (const auto &[Type, Count] : Counts) {
        Sizes.push_back({ Type, Count });
    }
    vk::DescriptorPoolCreateFlags Flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
    if (UpdateAfterBind) {
        Flags |= vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind;
    }
    vk::DescriptorPoolCreateInfo Info(Flags, SetsPerPage, Sizes);
    return Device->handle().createDescriptorPool(Info);
}

std::optional<vk::raii::DescriptorSet> VulkanDescriptorAllocator::tryAllocate(vk::DescriptorPool Pool,
                                                                              vk::DescriptorSetLayout Layout,
                                                                              uint32_t VariableArrayCount) const {
    vk::DescriptorSetVariableDescriptorCountAllocateInfo VariableInfo{};
    if (VariableArrayCount > 0) {
        VariableInfo.setDescriptorSetCount(1).setPDescriptorCounts(&VariableArrayCount);
    }
    vk::DescriptorSetAllocateInfo Info(Pool, Layout);
    if (VariableArrayCount > 0) {
        Info.setPNext(&VariableInfo);
    }
    try {
        vk::raii::DescriptorSets Sets = Device->handle().allocateDescriptorSets(Info);
        vk::raii::DescriptorSet Set = std::move(Sets.front());
        return std::optional<vk::raii::DescriptorSet>(std::move(Set));
    } catch (const vk::SystemError &Error) {
        const auto Code = static_cast<vk::Result>(Error.code().value());
        if (Code == vk::Result::eErrorOutOfPoolMemory || Code == vk::Result::eErrorFragmentedPool) {
            return std::nullopt;
        }
        throw;
    }
}

VulkanDescriptorAllocation VulkanDescriptorAllocator::allocate(vk::DescriptorSetLayout Layout,
                                                               std::span<const BindGroupLayoutEntry> Entries,
                                                               uint32_t VariableArrayCount,
                                                               bool UpdateAfterBind) {
    std::lock_guard Lock(Mutex);
    for (const auto &Page : Pools) {
        if (Page.UpdateAfterBind != UpdateAfterBind) {
            continue;
        }
        auto Set = tryAllocate(*Page.Pool, Layout, VariableArrayCount);
        if (Set) {
            return VulkanDescriptorAllocation{ *Page.Pool, std::move(Set) };
        }
    }
    vk::raii::DescriptorPool Pool = createPool(Entries, VariableArrayCount, UpdateAfterBind);
    auto Set = tryAllocate(*Pool, Layout, VariableArrayCount);
    if (!Set) {
        throw std::runtime_error("VulkanDescriptorAllocator: 新池无法分配描述符集");
    }
    vk::DescriptorPool RawPool = *Pool;
    PoolPage Page;
    Page.Pool = std::move(Pool);
    Page.UpdateAfterBind = UpdateAfterBind;
    Pools.push_back(std::move(Page));
    return VulkanDescriptorAllocation{ RawPool, std::move(Set) };
}

void VulkanDescriptorAllocator::release(VulkanDescriptorAllocation &Allocation) noexcept {
    // raii DescriptorSet 析构即调用 vkFreeDescriptorSets 归还池(池带 FREE 标志)
    Allocation.Set.reset();
}

} // namespace pictor::rhi
