// VulkanBindGroup.cpp — 布局(兼容键)/ 绑定组(arena 分配 + 防御性校验).

#include "VulkanBindGroup.hpp"
#include "VulkanDevice.hpp"
#include "VulkanHash.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

namespace {

[[nodiscard]] vk::DescriptorBindingFlags toVkBindingFlags(EDescriptorBindingFlags Flags) noexcept {
    vk::DescriptorBindingFlags Out{};
    if (Flags.hasAny(EDescriptorBindingFlag_t::UpdateAfterBind)) Out |= vk::DescriptorBindingFlagBits::eUpdateAfterBind;
    if (Flags.hasAny(EDescriptorBindingFlag_t::PartiallyBound)) Out |= vk::DescriptorBindingFlagBits::ePartiallyBound;
    if (Flags.hasAny(EDescriptorBindingFlag_t::VariableArrayCount)) Out |= vk::DescriptorBindingFlagBits::eVariableDescriptorCount;
    return Out;
}

[[nodiscard]] uint64_t layoutCompatibilityHash(std::span<const BindGroupLayoutEntry> Entries) {
    uint64_t Hash = FnvOffsetBasis;
    for (const auto &E : Entries) {
        hashValue(Hash, E.Binding);
        hashValue(Hash, static_cast<uint32_t>(E.Type));
        hashValue(Hash, E.ArrayCount);
        hashValue(Hash, E.Visibility.Value);
        hashValue(Hash, E.Flags.Value);
    }
    return Hash;
}

} // namespace

std::shared_ptr<RBindGroupLayout> createVulkanBindGroupLayout(VulkanDevice &Device,
                                                              const BindGroupLayoutDescriptor &Desc) {
    Device.requireReady();
    // 排序 + 校验(变长数组必须是最大 binding 号)
    std::vector<BindGroupLayoutEntry> Entries = Desc.Entries;
    std::sort(Entries.begin(), Entries.end(),
              [](const BindGroupLayoutEntry &A, const BindGroupLayoutEntry &B) { return A.Binding < B.Binding; });
    for (size_t I = 0; I < Entries.size(); ++I) {
        if (I > 0 && Entries[I].Binding == Entries[I - 1].Binding) {
            throw std::invalid_argument("createBindGroupLayout: 重复的 binding 号");
        }
        if (Entries[I].Flags.hasAny(EDescriptorBindingFlag_t::VariableArrayCount)) {
            if (I + 1 != Entries.size()) {
                throw std::invalid_argument("createBindGroupLayout: 变长数组必须是最大 binding 号");
            }
            if (Entries[I].Flags.hasAny(EDescriptorBindingFlag_t::UpdateAfterBind) == false &&
                !Device.capabilities().DescriptorIndexing) {
                throw std::invalid_argument("createBindGroupLayout: 变长数组需要 descriptor indexing");
            }
        }
    }
    std::vector<vk::DescriptorSetLayoutBinding> Bindings;
    std::vector<vk::DescriptorBindingFlags> BindingFlags;
    Bindings.reserve(Entries.size());
    for (const auto &E : Entries) {
        Bindings.push_back({ E.Binding, toVkDescriptorType(E.Type), E.ArrayCount, toVkShaderStages(E.Visibility) });
        BindingFlags.push_back(toVkBindingFlags(E.Flags));
    }
    vk::DescriptorSetLayoutBindingFlagsCreateInfo FlagsInfo{};
    const bool AnyFlags = std::any_of(BindingFlags.begin(), BindingFlags.end(),
                                      [](const vk::DescriptorBindingFlags &F) { return static_cast<uint32_t>(F) != 0; });
    if (AnyFlags) {
        FlagsInfo.setBindingFlags(BindingFlags);
    }
    vk::DescriptorSetLayoutCreateInfo Info({}, Bindings);
    if (AnyFlags) {
        Info.setPNext(&FlagsInfo);
    }
    vk::raii::DescriptorSetLayout Layout = Device.handle().createDescriptorSetLayout(Info);
    // 兼容键(引擎层去重)
    std::vector<std::byte> Key(Entries.size() * sizeof(BindGroupLayoutEntry));
    if (!Key.empty()) {
        std::memcpy(Key.data(), Entries.data(), Key.size());
    }
    return std::make_shared<VulkanBindGroupLayout>(&Device, Desc, std::move(Layout),
                                                   layoutCompatibilityHash(Entries), std::move(Key));
}

std::shared_ptr<RBindGroup> createVulkanBindGroup(VulkanDevice &Device, const BindGroupDescriptor &Desc) {
    Device.requireReady();
    auto *Layout = static_cast<VulkanBindGroupLayout *>(Desc.Layout.get());
    if (!Layout) {
        throw std::runtime_error("createBindGroup: 缺少 BindGroupLayout");
    }

    const auto LayoutEntries = Layout->getEntries();
    // 变长数组与 update-after-bind
    uint32_t VariableCount = 0;
    bool UpdateAfterBind = false;
    for (const auto &E : LayoutEntries) {
        if (E.Flags.hasAny(EDescriptorBindingFlag_t::UpdateAfterBind)) UpdateAfterBind = true;
        if (E.Flags.hasAny(EDescriptorBindingFlag_t::VariableArrayCount)) {
            const auto Found = std::find_if(Desc.Entries.begin(), Desc.Entries.end(),
                                            [&](const BindGroupEntry &Entry) { return Entry.Binding == E.Binding; });
            if (Found != Desc.Entries.end()) {
                VariableCount = std::max(1u, E.ArrayCount);
            }
        }
    }

    VulkanDescriptorAllocation Allocation = Device.descriptorAllocator().allocate(
        Layout->vkLayout(), LayoutEntries, VariableCount, UpdateAfterBind);

    std::vector<vk::WriteDescriptorSet> Writes;
    std::vector<vk::DescriptorImageInfo> ImageInfos;
    std::vector<vk::DescriptorBufferInfo> BufferInfos;
    // vulkan.hpp 的 setBufferInfo/setImageInfo 只存元素指针(不内联拷贝):
    // 预先 reserve 防止 push_back 扩容后先前 Write 的 pBufferInfo/pImageInfo
    // 悬空(同类别 ≥2 个条目的绑定组会触发; B1 场景 set0 = 2×UBO + 1×CIS)。
    ImageInfos.reserve(Desc.Entries.size());
    BufferInfos.reserve(Desc.Entries.size());
    std::vector<vk::raii::BufferView> TexelBufferViews;
    std::vector<std::shared_ptr<RBuffer>> KeepAliveBuffers;
    std::vector<std::shared_ptr<RImageView>> KeepAliveViews;
    std::vector<std::shared_ptr<RSampler>> KeepAliveSamplers;
    Writes.reserve(Desc.Entries.size());

    for (const auto &Entry : Desc.Entries) {
        const BindGroupLayoutEntry *LayoutEntry = nullptr;
        for (const auto &E : LayoutEntries) {
            if (E.Binding == Entry.Binding) {
                LayoutEntry = &E;
                break;
            }
        }
        if (!LayoutEntry) {
            throw std::invalid_argument("createBindGroup: 绑定点不在布局中");
        }
        const vk::DescriptorType DType = toVkDescriptorType(LayoutEntry->Type);
        vk::WriteDescriptorSet Write(Allocation.vkSet(), Entry.Binding, Entry.ArrayElement, 1, DType);

        switch (Entry.Resource.index()) {
            case 0: {   // BufferBinding
                const auto &B = std::get<BufferBinding>(Entry.Resource);
                auto *Buffer = static_cast<VulkanBuffer *>(B.Buffer.get());
                if (B.Offset % Device.limits().MinUniformBufferOffsetAlignment != 0 &&
                    (LayoutEntry->Type == EDescriptorType::UniformBuffer ||
                     LayoutEntry->Type == EDescriptorType::DynamicUniformBuffer)) {
                    throw std::invalid_argument("createBindGroup: UBO 偏移未对齐");
                }
                BufferInfos.push_back({ Buffer->vkBuffer(), B.Offset, B.Size == 0 ? VK_WHOLE_SIZE : B.Size });
                Write.setBufferInfo(BufferInfos.back());
                KeepAliveBuffers.push_back(B.Buffer);
                break;
            }
            case 1: {   // TexelBufferBinding — 接口未携带视图格式, 回退 R32_UINT
                const auto &B = std::get<TexelBufferBinding>(Entry.Resource);
                auto *Buffer = static_cast<VulkanBuffer *>(B.Buffer.get());
                vk::BufferViewCreateInfo ViewInfo({}, Buffer->vkBuffer(), vk::Format::eR32Uint,
                                                  B.Offset, B.Size == 0 ? VK_WHOLE_SIZE : B.Size);
                TexelBufferViews.push_back(Device.handle().createBufferView(ViewInfo));
                const vk::BufferView View = *TexelBufferViews.back();
                Write.setTexelBufferView(View);
                KeepAliveBuffers.push_back(B.Buffer);
                break;
            }
            case 2: {   // TextureBinding → ShaderReadOnly
                const auto &B = std::get<TextureBinding>(Entry.Resource);
                ImageInfos.push_back({ nullptr, static_cast<VulkanImageView *>(B.View.get())->vkImageView(),
                                       vk::ImageLayout::eShaderReadOnlyOptimal });
                Write.setImageInfo(ImageInfos.back());
                KeepAliveViews.push_back(B.View);
                break;
            }
            case 3: {   // StorageTextureBinding → GENERAL
                const auto &B = std::get<StorageTextureBinding>(Entry.Resource);
                ImageInfos.push_back({ nullptr, static_cast<VulkanImageView *>(B.View.get())->vkImageView(),
                                       vk::ImageLayout::eGeneral });
                Write.setImageInfo(ImageInfos.back());
                KeepAliveViews.push_back(B.View);
                break;
            }
            case 4: {   // SamplerBinding
                const auto &B = std::get<SamplerBinding>(Entry.Resource);
                ImageInfos.push_back({ static_cast<VulkanSampler *>(B.Sampler.get())->vkSampler(), nullptr,
                                       vk::ImageLayout::eUndefined });
                Write.setImageInfo(ImageInfos.back());
                KeepAliveSamplers.push_back(B.Sampler);
                break;
            }
            default: {  // CombinedImageSamplerBinding
                const auto &B = std::get<CombinedImageSamplerBinding>(Entry.Resource);
                ImageInfos.push_back({ static_cast<VulkanSampler *>(B.Sampler.get())->vkSampler(),
                                       static_cast<VulkanImageView *>(B.View.get())->vkImageView(),
                                       vk::ImageLayout::eShaderReadOnlyOptimal });
                Write.setImageInfo(ImageInfos.back());
                KeepAliveViews.push_back(B.View);
                KeepAliveSamplers.push_back(B.Sampler);
                break;
            }
        }
        Writes.push_back(Write);
    }
    Device.handle().updateDescriptorSets(Writes, {});
    return std::make_shared<VulkanBindGroup>(&Device, Desc.Layout, std::move(Allocation),
                                             std::move(TexelBufferViews), std::move(KeepAliveBuffers),
                                             std::move(KeepAliveViews), std::move(KeepAliveSamplers));
}

VulkanBindGroupLayout::VulkanBindGroupLayout(VulkanDevice *InDevice, const BindGroupLayoutDescriptor &InDesc,
                                             vk::raii::DescriptorSetLayout &&InHandle,
                                             uint64_t InCompatibilityHash, std::vector<std::byte> InCompatibilityKey)
    : Device(InDevice), Entries(InDesc.Entries),
      CompatibilityHash(InCompatibilityHash), CompatibilityKey(std::move(InCompatibilityKey)),
      DebugName(InDesc.DebugName), Handle(std::move(InHandle)) {
    NativeHandle = toVoidHandle(static_cast<VkDescriptorSetLayout>(*Handle));
    if (!DebugName.empty()) {
        Device->setDebugName(VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, static_cast<VkDescriptorSetLayout>(*Handle), DebugName);
    }
}

VulkanBindGroup::VulkanBindGroup(VulkanDevice *InDevice, std::shared_ptr<RBindGroupLayout> InLayout,
                                 VulkanDescriptorAllocation InAllocation,
                                 std::vector<vk::raii::BufferView> InTexelBufferViews,
                                 std::vector<std::shared_ptr<RBuffer>> InKeepAliveBuffers,
                                 std::vector<std::shared_ptr<RImageView>> InKeepAliveViews,
                                 std::vector<std::shared_ptr<RSampler>> InKeepAliveSamplers)
    : Device(InDevice), Layout(std::move(InLayout)), Allocation(std::move(InAllocation)),
      TexelBufferViews(std::move(InTexelBufferViews)), KeepAliveBuffers(std::move(InKeepAliveBuffers)),
      KeepAliveViews(std::move(InKeepAliveViews)), KeepAliveSamplers(std::move(InKeepAliveSamplers)) {
    NativeHandle = toVoidHandle(static_cast<VkDescriptorSet>(Allocation.vkSet()));
}

VulkanBindGroup::~VulkanBindGroup() {
    if (Allocation.Set) {
        Device->descriptorAllocator().release(Allocation);
        Allocation.Set.reset();
    }
}

} // namespace pictor::rhi
