// VulkanPipeline.cpp — 布局/缓存/管线创建(校验 + 内容缓存键 + 动态渲染双路径).

#include "VulkanPipeline.hpp"
#include "VulkanDevice.hpp"
#include "VulkanHash.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

namespace {

// ===========================================================================
// FNV-1a 内容缓存键(声明为动态状态的字段剔除)
// ===========================================================================

[[nodiscard]] uint64_t hashShaderStage(const PipelineShaderStage &Stage) {
    uint64_t Hash = FnvOffsetBasis;
    auto *Shader = static_cast<VulkanShader *>(Stage.Shader.get());
    hashValue(Hash, Shader->getContentHash());
    const std::string Entry = Shader->entryPoint();
    for (const char C : Entry) {
        Hash ^= static_cast<uint8_t>(C);
        Hash *= FnvPrime;
    }
    // 特化常量按 Id 排序后参与
    std::vector<SpecializationConstant> Constants = Stage.Specialization;
    std::sort(Constants.begin(), Constants.end(),
              [](const SpecializationConstant &A, const SpecializationConstant &B) { return A.Id < B.Id; });
    for (const auto &C : Constants) {
        hashValue(Hash, C.Id);
        hashBytes(Hash, C.Data);
    }
    return Hash;
}

// 浮点字段按位入哈希(hashValue 仅接受整型; 位模式相等即状态相等 —— 0.0f
// 与 -0.0f 位不同但管线状态语义等价, 按位即可, 不损失正确性)。
[[nodiscard]] uint32_t floatBits(float Value) noexcept {
    uint32_t Bits = 0;
    std::memcpy(&Bits, &Value, sizeof(Bits));
    return Bits;
}

[[nodiscard]] uint64_t hashGraphicsPipeline(const GraphicsPipelineDescriptor &Desc) {
    uint64_t Hash = FnvOffsetBasis;
    if (Desc.Layout) {
        hashValue(Hash, static_cast<VulkanPipelineLayout *>(Desc.Layout.get())->getCompatibilityHash());
    }
    if (Desc.Vertex.Shader) hashValue(Hash, hashShaderStage(Desc.Vertex));
    if (Desc.Pixel.Shader) hashValue(Hash, hashShaderStage(Desc.Pixel));
    if (Desc.Geometry.Shader) hashValue(Hash, hashShaderStage(Desc.Geometry));
    if (Desc.TessControl.Shader) hashValue(Hash, hashShaderStage(Desc.TessControl));
    if (Desc.TessEvaluation.Shader) hashValue(Hash, hashShaderStage(Desc.TessEvaluation));
    if (Desc.Mesh.Shader) hashValue(Hash, hashShaderStage(Desc.Mesh));
    if (Desc.Task.Shader) hashValue(Hash, hashShaderStage(Desc.Task));

    const bool MeshPath = static_cast<bool>(Desc.Mesh.Shader);
    if (!MeshPath) {
        // 顶点输入(声明 VertexInput 动态时剔除)
        if (!Desc.DynamicStates.hasAny(EDynamicState_t::VertexInput)) {
            for (const auto &B : Desc.VertexInput.Buffers) {
                hashValue(Hash, B.Binding);
                hashValue(Hash, B.Stride);
                hashValue(Hash, static_cast<uint32_t>(B.Rate));
            }
            for (const auto &A : Desc.VertexInput.Attributes) {
                hashValue(Hash, A.Location);
                hashValue(Hash, A.Binding);
                hashValue(Hash, static_cast<uint32_t>(A.Format));
                hashValue(Hash, A.Offset);
            }
        }
        if (!Desc.DynamicStates.hasAny(EDynamicState_t::PrimitiveTopology)) {
            hashValue(Hash, static_cast<uint32_t>(Desc.InputAssembly.Topology));
        }
        hashValue(Hash, Desc.InputAssembly.PrimitiveRestart ? 1u : 0u);
        hashValue(Hash, Desc.InputAssembly.PatchControlPoints);
    }
    // 光栅化(动态字段剔除)
    if (!Desc.DynamicStates.hasAny(EDynamicState_t::CullMode)) hashValue(Hash, static_cast<uint32_t>(Desc.Rasterizer.Cull));
    if (!Desc.DynamicStates.hasAny(EDynamicState_t::FrontFace)) hashValue(Hash, static_cast<uint32_t>(Desc.Rasterizer.FrontFace));
    hashValue(Hash, static_cast<uint32_t>(Desc.Rasterizer.Fill));
    hashValue(Hash, Desc.Rasterizer.DepthClamp ? 1u : 0u);
    hashValue(Hash, Desc.Rasterizer.Discard ? 1u : 0u);
    hashValue(Hash, Desc.Rasterizer.DepthBiasEnable ? 1u : 0u);
    // 评审修复: bias 值/线宽仅在被声明为动态状态时才能从键中剔除 ——
    // 此前无条件缺失, 静态声明下仅 bias 值不同的管线键碰撞 → 引擎去重/
    // 磁盘缓存绑定错误 PSO。
    if (!Desc.DynamicStates.hasAny(EDynamicState_t::DepthBias)) {
        hashValue(Hash, floatBits(Desc.Rasterizer.DepthBiasConstant));
        hashValue(Hash, floatBits(Desc.Rasterizer.DepthBiasClamp));
        hashValue(Hash, floatBits(Desc.Rasterizer.DepthBiasSlope));
    }
    if (!Desc.DynamicStates.hasAny(EDynamicState_t::LineWidth)) {
        hashValue(Hash, floatBits(Desc.Rasterizer.LineWidth));
    }
    // 深度/模板(动态字段剔除)
    const bool HasDepth = Desc.Rendering.DepthFormat != EFormat::Undefined || Desc.Rendering.StencilFormat != EFormat::Undefined;
    if (HasDepth) {
        if (!Desc.DynamicStates.hasAny(EDynamicState_t::DepthTestEnable)) hashValue(Hash, Desc.DepthStencil.DepthTest ? 1u : 0u);
        if (!Desc.DynamicStates.hasAny(EDynamicState_t::DepthWriteEnable)) hashValue(Hash, Desc.DepthStencil.DepthWrite ? 1u : 0u);
        if (!Desc.DynamicStates.hasAny(EDynamicState_t::DepthCompareOp)) hashValue(Hash, static_cast<uint32_t>(Desc.DepthStencil.DepthCompare));
        hashValue(Hash, Desc.DepthStencil.DepthBoundsTest ? 1u : 0u);
        if (!Desc.DynamicStates.hasAny(EDynamicState_t::DepthBounds)) {
            hashValue(Hash, floatBits(Desc.DepthStencil.MinDepthBounds));
            hashValue(Hash, floatBits(Desc.DepthStencil.MaxDepthBounds));
        }
        if (!Desc.DynamicStates.hasAny(EDynamicState_t::StencilTestEnable)) hashValue(Hash, Desc.DepthStencil.StencilTest ? 1u : 0u);
        if (Desc.DepthStencil.StencilTest) {
            // 评审修复: 模板面状态(操作/比较/掩码/参考)此前完全不入键 ——
            // 仅模板参数不同的管线键碰撞。各字段按对应动态状态剔除。
            const auto hashFace = [&](StencilFaceState const& Face) {
                if (!Desc.DynamicStates.hasAny(EDynamicState_t::StencilOp)) {
                    hashValue(Hash, static_cast<uint32_t>(Face.Fail));
                    hashValue(Hash, static_cast<uint32_t>(Face.Pass));
                    hashValue(Hash, static_cast<uint32_t>(Face.DepthFail));
                }
                hashValue(Hash, static_cast<uint32_t>(Face.Compare));
                if (!Desc.DynamicStates.hasAny(EDynamicState_t::StencilCompareMask)) hashValue(Hash, Face.CompareMask);
                if (!Desc.DynamicStates.hasAny(EDynamicState_t::StencilWriteMask)) hashValue(Hash, Face.WriteMask);
                if (!Desc.DynamicStates.hasAny(EDynamicState_t::StencilReference)) hashValue(Hash, Face.Reference);
            };
            hashFace(Desc.DepthStencil.Front);
            hashFace(Desc.DepthStencil.Back);
        }
    }
    // 混合
    for (uint32_t I = 0; I < Desc.Rendering.ColorAttachmentCount; ++I) {
        const auto &A = Desc.Blend.Attachments[I];
        hashValue(Hash, A.Enable ? 1u : 0u);
        hashValue(Hash, static_cast<uint32_t>(A.Color.Src));
        hashValue(Hash, static_cast<uint32_t>(A.Color.Dst));
        hashValue(Hash, static_cast<uint32_t>(A.Color.Op));
        // 评审修复: Alpha 三元组此前缺失(颜色与 alpha 混合可独立不同)
        hashValue(Hash, static_cast<uint32_t>(A.Alpha.Src));
        hashValue(Hash, static_cast<uint32_t>(A.Alpha.Dst));
        hashValue(Hash, static_cast<uint32_t>(A.Alpha.Op));
        hashValue(Hash, static_cast<uint32_t>(A.WriteMask.Value));   // uint8 → 显式扩宽(防移位溢出告警)
    }
    // 评审修复: LogicOp(静态管线状态)与多重采样状态此前整体不入键
    hashValue(Hash, Desc.Blend.LogicOpEnable ? 1u : 0u);
    if (Desc.Blend.LogicOpEnable) {
        hashValue(Hash, static_cast<uint32_t>(Desc.Blend.LogicOp));
    }
    hashValue(Hash, Desc.Multisample.SampleShading ? 1u : 0u);
    hashValue(Hash, floatBits(Desc.Multisample.MinSampleShading));
    hashValue(Hash, Desc.Multisample.SampleMask);
    hashValue(Hash, Desc.Multisample.AlphaToCoverage ? 1u : 0u);
    hashValue(Hash, Desc.Multisample.AlphaToOne ? 1u : 0u);
    // 渲染签名
    for (uint32_t I = 0; I < Desc.Rendering.ColorAttachmentCount; ++I) {
        hashValue(Hash, static_cast<uint32_t>(Desc.Rendering.ColorFormats[I]));
    }
    hashValue(Hash, Desc.Rendering.ColorAttachmentCount);
    hashValue(Hash, static_cast<uint32_t>(Desc.Rendering.DepthFormat));
    hashValue(Hash, static_cast<uint32_t>(Desc.Rendering.StencilFormat));
    hashValue(Hash, static_cast<uint32_t>(Desc.Rendering.Samples));
    hashValue(Hash, Desc.DynamicStates.Value);
    return Hash;
}

// ===========================================================================
// 校验
// ===========================================================================

void validateGraphicsPipelineDescriptor(const GraphicsPipelineDescriptor &Desc, VulkanDevice &Device) {
    const bool MeshPath = static_cast<bool>(Desc.Mesh.Shader);
    const bool VertexPath = static_cast<bool>(Desc.Vertex.Shader);
    if (MeshPath == VertexPath) {
        throw std::invalid_argument("createGraphicsPipeline: 顶点与网格着色器必须二选一");
    }
    if (Desc.Task.Shader && !MeshPath) {
        throw std::invalid_argument("createGraphicsPipeline: Task 着色器要求 Mesh 着色器");
    }
    if (MeshPath && (Desc.Geometry.Shader || Desc.TessControl.Shader || Desc.TessEvaluation.Shader)) {
        throw std::invalid_argument("createGraphicsPipeline: 网格路径不能使用几何/曲面细分着色器");
    }
    if (MeshPath && (!Desc.VertexInput.Buffers.empty() || !Desc.VertexInput.Attributes.empty())) {
        throw std::invalid_argument("createGraphicsPipeline: 网格路径不能使用传统顶点输入");
    }
    if (MeshPath && !Device.capabilities().MeshShader) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持网格着色器");
    }
    if (Desc.Pixel.Shader == nullptr && Desc.Rendering.ColorAttachmentCount != 0 && !Desc.Rasterizer.Discard) {
        throw std::invalid_argument("createGraphicsPipeline: 带颜色附件的管线需要像素着色器(或开启 Discard)");
    }
    const bool HasHull = static_cast<bool>(Desc.TessControl.Shader);
    const bool HasDomain = static_cast<bool>(Desc.TessEvaluation.Shader);
    if (HasHull != HasDomain) {
        throw std::invalid_argument("createGraphicsPipeline: Hull 与 Domain 着色器必须成对出现");
    }
    if (!MeshPath && Desc.InputAssembly.Topology == EPrimitiveTopology::TriangleFan) {
        throw std::invalid_argument("createGraphicsPipeline: Vulkan 不支持 TriangleFan(引擎应转 TriangleStrip)");
    }
    if (Desc.Geometry.Shader && !Device.features().GeometryShader) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持几何着色器");
    }
    if (HasHull && !Device.features().TessellationShader) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持曲面细分");
    }
    if (!Desc.DynamicStates.hasAny(EDynamicState_t::Viewport) || !Desc.DynamicStates.hasAny(EDynamicState_t::Scissor)) {
        throw std::invalid_argument("createGraphicsPipeline: 视口/裁剪必须为动态状态(描述符不含静态值)");
    }
    constexpr uint64_t KnownDynamicStates = (1ull << 18) - 1;
    if ((Desc.DynamicStates.Value & ~KnownDynamicStates) != 0) {
        throw std::invalid_argument("createGraphicsPipeline: 请求了未知的动态状态位");
    }
    const auto &Features = Device.features();
    if (Desc.Rasterizer.Fill != EFillMode::Solid && !Features.FillModeNonSolid) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持线框模式");
    }
    if (Desc.Rasterizer.DepthClamp && !Features.DepthClamp) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持深度钳制");
    }
    if (Desc.DepthStencil.DepthBoundsTest && !Device.capabilities().DepthBounds) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持深度边界测试");
    }
    if (Desc.Multisample.SampleShading && !Features.SampleRateShading) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持逐采样着色");
    }
    if (Desc.Multisample.AlphaToOne && !Features.AlphaToOne) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持 AlphaToOne");
    }
    if (!Desc.DynamicStates.hasAny(EDynamicState_t::LineWidth) && Desc.Rasterizer.LineWidth != 1.0f && !Features.WideLines) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持宽线");
    }
    if (Desc.Blend.LogicOpEnable && !Device.capabilities().LogicOp) {
        throw std::invalid_argument("createGraphicsPipeline: 设备不支持逻辑混合");
    }
    // 扩展动态状态门控
    const bool NeedsExtendedDynamicState =
        Desc.DynamicStates.hasAny(EDynamicState_t::CullMode) || Desc.DynamicStates.hasAny(EDynamicState_t::FrontFace) ||
        Desc.DynamicStates.hasAny(EDynamicState_t::PrimitiveTopology) || Desc.DynamicStates.hasAny(EDynamicState_t::DepthTestEnable) ||
        Desc.DynamicStates.hasAny(EDynamicState_t::DepthWriteEnable) || Desc.DynamicStates.hasAny(EDynamicState_t::DepthCompareOp) ||
        Desc.DynamicStates.hasAny(EDynamicState_t::StencilTestEnable) || Desc.DynamicStates.hasAny(EDynamicState_t::StencilOp);
    if (NeedsExtendedDynamicState && !Device.capabilities().ExtendedDynamicState) {
        throw std::invalid_argument("createGraphicsPipeline: 请求了扩展动态状态但设备不支持");
    }
    if (Desc.DynamicStates.hasAny(EDynamicState_t::VertexInput) && !Device.capabilities().VertexInputDynamicState) {
        throw std::invalid_argument("createGraphicsPipeline: 请求了动态顶点输入但设备不支持");
    }
}

// 动态状态向量
[[nodiscard]] std::vector<vk::DynamicState> buildDynamicStates(const EDynamicStates &States) {
    std::vector<vk::DynamicState> Out = { vk::DynamicState::eViewport, vk::DynamicState::eScissor };
    if (States.hasAny(EDynamicState_t::LineWidth)) Out.push_back(vk::DynamicState::eLineWidth);
    if (States.hasAny(EDynamicState_t::DepthBias)) Out.push_back(vk::DynamicState::eDepthBias);
    if (States.hasAny(EDynamicState_t::BlendConstants)) Out.push_back(vk::DynamicState::eBlendConstants);
    if (States.hasAny(EDynamicState_t::DepthBounds)) Out.push_back(vk::DynamicState::eDepthBounds);
    if (States.hasAny(EDynamicState_t::StencilCompareMask)) Out.push_back(vk::DynamicState::eStencilCompareMask);
    if (States.hasAny(EDynamicState_t::StencilWriteMask)) Out.push_back(vk::DynamicState::eStencilWriteMask);
    if (States.hasAny(EDynamicState_t::StencilReference)) Out.push_back(vk::DynamicState::eStencilReference);
    if (States.hasAny(EDynamicState_t::CullMode)) Out.push_back(vk::DynamicState::eCullMode);
    if (States.hasAny(EDynamicState_t::FrontFace)) Out.push_back(vk::DynamicState::eFrontFace);
    if (States.hasAny(EDynamicState_t::PrimitiveTopology)) Out.push_back(vk::DynamicState::ePrimitiveTopologyEXT);
    if (States.hasAny(EDynamicState_t::DepthTestEnable)) Out.push_back(vk::DynamicState::eDepthTestEnable);
    if (States.hasAny(EDynamicState_t::DepthWriteEnable)) Out.push_back(vk::DynamicState::eDepthWriteEnable);
    if (States.hasAny(EDynamicState_t::DepthCompareOp)) Out.push_back(vk::DynamicState::eDepthCompareOp);
    if (States.hasAny(EDynamicState_t::StencilTestEnable)) Out.push_back(vk::DynamicState::eStencilTestEnable);
    if (States.hasAny(EDynamicState_t::StencilOp)) Out.push_back(vk::DynamicState::eStencilOp);
    if (States.hasAny(EDynamicState_t::VertexInput)) Out.push_back(vk::DynamicState::eVertexInputEXT);
    return Out;
}

// per-stage SpecializationInfo(两阶段构建保证向量扩容后指针稳定)
struct StageStorage {
    vk::PipelineShaderStageCreateInfo Info{};
    std::vector<vk::SpecializationMapEntry> Entries;
    std::vector<std::byte> Data;
    vk::SpecializationInfo SpecInfo{};

    static StageStorage collect(const PipelineShaderStage &Stage, EShaderStage_t StageBit, VulkanDevice &Device) {
        StageStorage Storage;
        auto *Shader = static_cast<VulkanShader *>(Stage.Shader.get());
        Storage.Info = vk::PipelineShaderStageCreateInfo({}, toVkShaderStage(StageBit),
                                                         Shader->vkModule(), Shader->entryPoint().c_str());
        for (const auto &C : Stage.Specialization) {
            Storage.Entries.push_back({ C.Id, static_cast<uint32_t>(Storage.Data.size()),
                                        static_cast<uint32_t>(C.Data.size()) });
            Storage.Data.insert(Storage.Data.end(), C.Data.begin(), C.Data.end());
        }
        return Storage;
    }

    void finalize() {
        if (!Entries.empty()) {
            SpecInfo = vk::SpecializationInfo{ static_cast<uint32_t>(Entries.size()), Entries.data(),
                                               Data.size(), Data.data() };
            Info.pSpecializationInfo = &SpecInfo;
        }
    }
};

[[nodiscard]] VulkanPipelineCache *getCache(const std::shared_ptr<RPipelineCache> &Cache, VulkanDevice &Device) {
    if (!Cache) {
        return nullptr;
    }
    auto *Result = dynamic_cast<VulkanPipelineCache *>(Cache.get());
    if (!Result || &Result->getDevice() != &Device) {
        throw std::invalid_argument("createPipeline: 管线缓存属于其他设备或后端");
    }
    return Result;
}

} // namespace

// ===========================================================================
// 布局 / 缓存
// ===========================================================================

std::shared_ptr<RPipelineLayout> createVulkanPipelineLayout(VulkanDevice &Device,
                                                            const PipelineLayoutDescriptor &Desc) {
    Device.requireReady();
    std::vector<vk::DescriptorSetLayout> SetLayouts;
    SetLayouts.reserve(Desc.BindGroupLayouts.size());
    uint64_t Hash = FnvOffsetBasis;
    for (const auto &L : Desc.BindGroupLayouts) {
        auto *Layout = static_cast<VulkanBindGroupLayout *>(L.get());
        SetLayouts.push_back(Layout->vkLayout());
        hashValue(Hash, Layout->getCompatibilityHash());
    }
    std::vector<vk::PushConstantRange> Ranges;
    Ranges.reserve(Desc.PushConstantRanges.size());
    for (const auto &R : Desc.PushConstantRanges) {
        if (R.Offset % 4 != 0 || R.Size % 4 != 0) {
            throw std::invalid_argument("createPipelineLayout: push constant 需 4 字节对齐");
        }
        if (R.Size > Device.limits().MaxPushConstantsSize) {
            throw std::invalid_argument("createPipelineLayout: push constant 超出设备上限");
        }
        for (const auto &Other : Desc.PushConstantRanges) {
            if (&R != &Other && R.Offset < Other.Offset + Other.Size && Other.Offset < R.Offset + R.Size) {
                throw std::invalid_argument("createPipelineLayout: push constant 区间重叠");
            }
        }
        Ranges.push_back({ toVkShaderStages(R.Stages), R.Offset, R.Size });
        hashValue(Hash, R.Stages.Value);
        hashValue(Hash, R.Offset);
        hashValue(Hash, R.Size);
    }
    vk::PipelineLayoutCreateInfo Info({}, SetLayouts, Ranges);
    vk::raii::PipelineLayout Layout = Device.handle().createPipelineLayout(Info);
    std::vector<std::byte> Key(Desc.PushConstantRanges.size() * sizeof(PushConstantRange));
    if (!Key.empty()) {
        std::memcpy(Key.data(), Desc.PushConstantRanges.data(), Key.size());
    }
    return std::make_shared<VulkanPipelineLayout>(&Device, Desc, std::move(Layout), Hash, std::move(Key));
}

std::shared_ptr<RPipelineCache> createVulkanPipelineCache(VulkanDevice &Device, const PipelineCacheDescriptor &Desc) {
    // 评审修复: 此前先 createPipelineCache 再立即析构(空转一次内核缓存
    // 创建+销毁), 包装器构造器内部自建真正的 vk::PipelineCache。
    return std::make_shared<VulkanPipelineCache>(&Device, Desc);
}

// ===========================================================================
// 图形 / 计算 / 光追管线
// ===========================================================================

std::shared_ptr<RPipeline> createVulkanGraphicsPipeline(VulkanDevice &Device,
                                                        const GraphicsPipelineDescriptor &Desc) {
    Device.requireReady();
    if (!Desc.Layout) {
        throw std::invalid_argument("createGraphicsPipeline: 缺少管线布局");
    }
    validateGraphicsPipelineDescriptor(Desc, Device);
    auto *Layout = static_cast<VulkanPipelineLayout *>(Desc.Layout.get());

    // 着色器阶段(规范顺序: VS → TCS → TES → GS → FS; mesh 路径: TS → MS → FS)
    std::vector<StageStorage> Stages;
    std::vector<vk::PipelineShaderStageCreateInfo> StageInfos;
    auto AddStage = [&](const PipelineShaderStage &Stage, EShaderStage_t Bit) {
        Stages.push_back(StageStorage::collect(Stage, Bit, Device));
        Stages.back().finalize();
        StageInfos.push_back(Stages.back().Info);
    };
    const bool MeshPath = static_cast<bool>(Desc.Mesh.Shader);
    if (MeshPath) {
        if (Desc.Task.Shader) AddStage(Desc.Task, EShaderStage_t::Task);
        AddStage(Desc.Mesh, EShaderStage_t::Mesh);
    } else {
        AddStage(Desc.Vertex, EShaderStage_t::Vertex);
        if (Desc.TessControl.Shader) AddStage(Desc.TessControl, EShaderStage_t::TessControl);
        if (Desc.TessEvaluation.Shader) AddStage(Desc.TessEvaluation, EShaderStage_t::TessEvaluation);
        if (Desc.Geometry.Shader) AddStage(Desc.Geometry, EShaderStage_t::Geometry);
    }
    if (Desc.Pixel.Shader) {
        AddStage(Desc.Pixel, EShaderStage_t::Pixel);
    }

    // 顶点输入(mesh 路径或动态顶点输入时为空)
    std::vector<vk::VertexInputBindingDescription> Bindings;
    std::vector<vk::VertexInputAttributeDescription> Attributes;
    if (!MeshPath && !Desc.DynamicStates.hasAny(EDynamicState_t::VertexInput)) {
        for (const auto &B : Desc.VertexInput.Buffers) {
            Bindings.push_back({ B.Binding, B.Stride, toVkVertexInputRate(B.Rate) });
        }
        for (const auto &A : Desc.VertexInput.Attributes) {
            const vk::Format Format = toVkVertexFormat(A.Format);
            if (Format == vk::Format::eUndefined) {
                throw std::invalid_argument("createGraphicsPipeline: 不支持的顶点属性格式");
            }
            Attributes.push_back({ A.Location, A.Binding, Format, A.Offset });
        }
    }
    vk::PipelineVertexInputStateCreateInfo VertexInput({}, Bindings, Attributes);
    vk::PipelineInputAssemblyStateCreateInfo InputAssembly(
        {}, MeshPath ? vk::PrimitiveTopology::eTriangleList : toVkTopology(Desc.InputAssembly.Topology),
        Desc.InputAssembly.PrimitiveRestart);
    vk::PipelineTessellationStateCreateInfo Tessellation({}, std::max(1u, Desc.InputAssembly.PatchControlPoints));
    vk::PipelineViewportStateCreateInfo ViewportState({}, 1, nullptr, 1, nullptr);
    vk::PipelineRasterizationStateCreateInfo Rasterizer(
        {}, Desc.Rasterizer.DepthClamp, Desc.Rasterizer.Discard, toVkPolygonMode(Desc.Rasterizer.Fill),
        toVkCullMode(Desc.Rasterizer.Cull), toVkFrontFace(Desc.Rasterizer.FrontFace),
        Desc.Rasterizer.DepthBiasEnable, Desc.Rasterizer.DepthBiasConstant,
        Desc.Rasterizer.DepthBiasClamp, Desc.Rasterizer.DepthBiasSlope, Desc.Rasterizer.LineWidth);
    vk::PipelineMultisampleStateCreateInfo Multisample({}, toVkSampleCount(Desc.Rendering.Samples),
                                                       Desc.Multisample.SampleShading, Desc.Multisample.MinSampleShading,
                                                       &Desc.Multisample.SampleMask, Desc.Multisample.AlphaToCoverage,
                                                       Desc.Multisample.AlphaToOne);
    vk::PipelineDepthStencilStateCreateInfo DepthStencil{};
    const bool HasDepth = Desc.Rendering.DepthFormat != EFormat::Undefined || Desc.Rendering.StencilFormat != EFormat::Undefined;
    if (HasDepth) {
        const auto &DS = Desc.DepthStencil;
        auto Face = [](const StencilFaceState &F) {
            return vk::StencilOpState{ toVkStencilOp(F.Fail), toVkStencilOp(F.Pass), toVkStencilOp(F.DepthFail),
                                       toVkCompareOp(F.Compare), F.CompareMask, F.WriteMask, F.Reference };
        };
        DepthStencil = vk::PipelineDepthStencilStateCreateInfo(
            {}, DS.DepthTest, DS.DepthWrite, toVkCompareOp(DS.DepthCompare), DS.DepthBoundsTest,
            DS.StencilTest, Face(DS.Front), Face(DS.Back), DS.MinDepthBounds, DS.MaxDepthBounds);
    }
    std::vector<vk::PipelineColorBlendAttachmentState> BlendAttachments;
    BlendAttachments.reserve(Desc.Rendering.ColorAttachmentCount);
    for (uint32_t I = 0; I < Desc.Rendering.ColorAttachmentCount; ++I) {
        const auto &B = Desc.Blend.Attachments[I];
        BlendAttachments.push_back({ B.Enable, toVkBlendFactor(B.Color.Src), toVkBlendFactor(B.Color.Dst),
                                     toVkBlendOp(B.Color.Op), toVkBlendFactor(B.Alpha.Src), toVkBlendFactor(B.Alpha.Dst),
                                     toVkBlendOp(B.Alpha.Op), toVkColorWriteMask(B.WriteMask) });
    }
    vk::PipelineColorBlendStateCreateInfo Blend({}, Desc.Blend.LogicOpEnable, toVkLogicOp(Desc.Blend.LogicOp),
                                                BlendAttachments);
    const std::vector<vk::DynamicState> Dynamic = buildDynamicStates(Desc.DynamicStates);
    vk::PipelineDynamicStateCreateInfo DynamicState({}, Dynamic);

    vk::GraphicsPipelineCreateInfo CreateInfo({}, StageInfos, &VertexInput, &InputAssembly,
                                              Desc.TessControl.Shader ? &Tessellation : nullptr,
                                              &ViewportState, &Rasterizer, &Multisample,
                                              HasDepth ? &DepthStencil : nullptr,
                                              &Blend, &DynamicState, Layout->vkLayout());
    // 注意: RenderingInfo/ColorFormats 必须存活至 createGraphicsPipeline 调用结束
    // (CreateInfo 持有其 pNext 指针), 声明在分支外.
    std::vector<vk::Format> ColorFormats;
    vk::PipelineRenderingCreateInfo RenderingInfo{};
    if (Device.capabilities().DynamicRendering) {
        // 动态渲染路径: 附件格式经 pNext 传入(数量精确), 不绑定 renderpass
        ColorFormats.resize(Desc.Rendering.ColorAttachmentCount);
        for (uint32_t I = 0; I < Desc.Rendering.ColorAttachmentCount; ++I) {
            ColorFormats[I] = toVkFormat(Desc.Rendering.ColorFormats[I]);
        }
        RenderingInfo = vk::PipelineRenderingCreateInfo(
            0, ColorFormats,
            Desc.Rendering.DepthFormat != EFormat::Undefined ? toVkFormat(Desc.Rendering.DepthFormat) : vk::Format::eUndefined,
            Desc.Rendering.StencilFormat != EFormat::Undefined ? toVkFormat(Desc.Rendering.StencilFormat) : vk::Format::eUndefined);
        CreateInfo.setPNext(&RenderingInfo);
    } else {
        // 1.0 基线: 绑定到与 RenderingSignature 兼容的 renderpass(缓存)
        CreateInfo.setRenderPass(Device.getRenderPassForSignature(Desc.Rendering));
    }

    auto *Cache = getCache(Desc.Cache, Device);
    std::unique_lock<std::mutex> CacheLock;
    if (Cache) {
        CacheLock = std::unique_lock(Cache->mutex());
    }
    vk::Optional<const vk::raii::PipelineCache> CacheParam = nullptr;
    if (Cache) {
        CacheParam = Cache->raiiCache();
    }
    vk::raii::Pipeline Pipeline = Device.handle().createGraphicsPipeline(CacheParam, CreateInfo);
    return std::make_shared<VulkanPipeline>(&Device, EPipelineType::Graphics, Desc.Layout, Desc.Rendering,
                                            Desc.DynamicStates, Desc.InputAssembly.Topology, MeshPath,
                                            hashGraphicsPipeline(Desc), Desc.DebugName, std::move(Pipeline));
}

std::shared_ptr<RPipeline> createVulkanComputePipeline(VulkanDevice &Device,
                                                       const ComputePipelineDescriptor &Desc) {
    Device.requireReady();
    if (!Desc.Compute.Shader) {
        throw std::invalid_argument("createComputePipeline: 缺少计算着色器");
    }
    if (!Desc.Layout) {
        throw std::invalid_argument("createComputePipeline: 缺少管线布局");
    }
    auto *Layout = static_cast<VulkanPipelineLayout *>(Desc.Layout.get());
    StageStorage Stage = StageStorage::collect(Desc.Compute, EShaderStage_t::Compute, Device);
    Stage.finalize();
    vk::ComputePipelineCreateInfo CreateInfo({}, Stage.Info, Layout->vkLayout());
    auto *Cache = getCache(Desc.Cache, Device);
    std::unique_lock<std::mutex> CacheLock;
    if (Cache) {
        CacheLock = std::unique_lock(Cache->mutex());
    }
    vk::Optional<const vk::raii::PipelineCache> CacheParam = nullptr;
    if (Cache) {
        CacheParam = Cache->raiiCache();
    }
    vk::raii::Pipeline Pipeline = Device.handle().createComputePipeline(CacheParam, CreateInfo);
    uint64_t Hash = FnvOffsetBasis;
    hashValue(Hash, static_cast<VulkanPipelineLayout *>(Desc.Layout.get())->getCompatibilityHash());
    hashValue(Hash, hashShaderStage(Desc.Compute));
    return std::make_shared<VulkanPipeline>(&Device, EPipelineType::Compute, Desc.Layout, RenderingSignature{},
                                            EDynamicStates{}, EPrimitiveTopology::TriangleList, false,
                                            Hash, Desc.DebugName, std::move(Pipeline));
}

std::shared_ptr<RPipeline> createVulkanRayTracingPipeline(VulkanDevice &Device,
                                                          const RayTracingPipelineDescriptor &Desc) {
    Device.requireReady();
    if (!Device.capabilities().RayTracing) {
        return nullptr;
    }
    if (!Desc.Layout) {
        throw std::invalid_argument("createRayTracingPipeline: 缺少管线布局");
    }
    if (Desc.Stages.empty() || Desc.Groups.empty()) {
        throw std::invalid_argument("createRayTracingPipeline: 缺少阶段或组");
    }
    auto *Layout = static_cast<VulkanPipelineLayout *>(Desc.Layout.get());
    std::vector<StageStorage> Stages;
    std::vector<vk::PipelineShaderStageCreateInfo> StageInfos;
    for (const auto &Stage : Desc.Stages) {
        const auto StageBit = static_cast<VulkanShader *>(Stage.Shader.get())->getStage();
        Stages.push_back(StageStorage::collect(Stage, StageBit, Device));
        Stages.back().finalize();
        StageInfos.push_back(Stages.back().Info);
    }
    std::vector<vk::RayTracingShaderGroupCreateInfoKHR> Groups;
    Groups.reserve(Desc.Groups.size());
    bool HasRaygen = false;
    for (const auto &G : Desc.Groups) {
        switch (G.Type) {
            case ERayGroupType::General: {
                if (G.GeneralShader == QueueFamilyIgnored) {
                    throw std::invalid_argument("createRayTracingPipeline: General 组缺少着色器");
                }
                Groups.push_back({ vk::RayTracingShaderGroupTypeKHR::eGeneral, G.GeneralShader, QueueFamilyIgnored,
                                   QueueFamilyIgnored, QueueFamilyIgnored });
                HasRaygen = true;   // general 组承担 raygen 职责(调用侧保证)
                break;
            }
            case ERayGroupType::TriangleHit:
                Groups.push_back({ vk::RayTracingShaderGroupTypeKHR::eTrianglesHitGroup, QueueFamilyIgnored,
                                   G.ClosestHitShader, G.AnyHitShader, QueueFamilyIgnored });
                break;
            case ERayGroupType::ProceduralHit:
                Groups.push_back({ vk::RayTracingShaderGroupTypeKHR::eProceduralHitGroup, QueueFamilyIgnored,
                                   G.ClosestHitShader, G.AnyHitShader, G.IntersectionShader });
                break;
        }
    }
    if (!HasRaygen) {
        throw std::invalid_argument("createRayTracingPipeline: 缺少 ray generation 组");
    }
    vk::RayTracingPipelineCreateInfoKHR CreateInfo({}, StageInfos, Groups, Desc.MaxRecursionDepth,
                                                   {}, {}, {}, Layout->vkLayout());
    auto *Cache = getCache(Desc.Cache, Device);
    std::unique_lock<std::mutex> CacheLock;
    if (Cache) {
        CacheLock = std::unique_lock(Cache->mutex());
    }
    // 光追管线经扩展函数创建(设备级 getProcAddr)
    const auto Fn = Device.handle().getProcAddr("vkCreateRayTracingPipelinesKHR");
    if (!Fn) {
        return nullptr;
    }
    auto CreateFn = reinterpret_cast<PFN_vkCreateRayTracingPipelinesKHR>(Fn);
    VkRayTracingPipelineCreateInfoKHR RawInfo = static_cast<VkRayTracingPipelineCreateInfoKHR>(CreateInfo);
    VkPipeline RawPipeline = VK_NULL_HANDLE;
    const VkResult Result = CreateFn(static_cast<VkDevice>(*Device.handle()), VK_NULL_HANDLE,
                                     Cache ? static_cast<VkPipelineCache>(Cache->vkCache()) : VK_NULL_HANDLE,
                                     1, &RawInfo, nullptr, &RawPipeline);
    if (Result != VK_SUCCESS || RawPipeline == VK_NULL_HANDLE) {
        std::fprintf(stderr, "[vulkan] vkCreateRayTracingPipelinesKHR 失败: %d\n", static_cast<int>(Result));
        return nullptr;
    }
    vk::raii::Pipeline Pipeline(Device.handle(), RawPipeline);
    uint64_t Hash = FnvOffsetBasis;
    hashValue(Hash, static_cast<VulkanPipelineLayout *>(Desc.Layout.get())->getCompatibilityHash());
    for (const auto &Stage : Desc.Stages) {
        hashValue(Hash, hashShaderStage(Stage));
    }
    return std::make_shared<VulkanPipeline>(&Device, EPipelineType::RayTracing, Desc.Layout, RenderingSignature{},
                                            EDynamicStates{}, EPrimitiveTopology::TriangleList, false,
                                            Hash, Desc.DebugName, std::move(Pipeline),
                                            static_cast<uint32_t>(Desc.Groups.size()));
}

// ===========================================================================
// VulkanPipelineLayout / VulkanPipelineCache / VulkanPipeline 构造
// ===========================================================================

VulkanPipelineLayout::VulkanPipelineLayout(VulkanDevice *InDevice, const PipelineLayoutDescriptor &Desc,
                                           vk::raii::PipelineLayout &&InHandle,
                                           uint64_t InCompatibilityHash, std::vector<std::byte> InCompatibilityKey)
    : Device(InDevice), Layouts(Desc.BindGroupLayouts), Ranges(Desc.PushConstantRanges),
      CompatibilityHash(InCompatibilityHash), CompatibilityKey(std::move(InCompatibilityKey)),
      DebugName(Desc.DebugName), Handle(std::move(InHandle)) {
    NativeHandle = toVoidHandle(static_cast<VkPipelineLayout>(*Handle));
    if (!DebugName.empty()) {
        Device->setDebugName(VK_OBJECT_TYPE_PIPELINE_LAYOUT, static_cast<VkPipelineLayout>(*Handle), DebugName);
    }
}

uint32_t VulkanPipelineLayout::getBindGroupLayoutCount() const noexcept {
    return static_cast<uint32_t>(Layouts.size());
}

const std::shared_ptr<RBindGroupLayout> &VulkanPipelineLayout::getBindGroupLayout(uint32_t Index) const {
    if (Index >= Layouts.size()) {
        throw std::out_of_range("VulkanPipelineLayout::getBindGroupLayout: 索引越界");
    }
    return Layouts[Index];
}

bool VulkanPipelineLayout::supportsPushConstants(EShaderStage Stages, uint32_t Offset, uint32_t Size) const noexcept {
    for (const auto &R : Ranges) {
        if ((R.Stages & Stages) == Stages && Offset >= R.Offset && Size <= R.Size && Offset <= R.Size - Size) {
            return true;
        }
    }
    return false;
}

VulkanPipelineCache::VulkanPipelineCache(VulkanDevice *InDevice, const PipelineCacheDescriptor &Desc)
    : Device(InDevice) {
    vk::PipelineCacheCreateInfo Info({}, Desc.InitialData.size(),
                                     Desc.InitialData.empty() ? nullptr : Desc.InitialData.data());
    Handle = Device->handle().createPipelineCache(Info);
}

void VulkanPipelineCache::merge(std::span<const std::shared_ptr<RPipelineCache>> Sources) {
    std::vector<vk::PipelineCache> Caches;
    Caches.reserve(Sources.size());
    for (const auto &Source : Sources) {
        auto *Cache = dynamic_cast<VulkanPipelineCache *>(Source.get());
        if (Cache && &Cache->getDevice() == Device) {
            Caches.push_back(Cache->vkCache());
        }
    }
    std::scoped_lock Lock(Mutex);
    Handle.merge(Caches);
}

std::vector<std::byte> VulkanPipelineCache::serialize() const {
    std::scoped_lock Lock(Mutex);
    const auto Bytes = Handle.getData();
    std::vector<std::byte> Result(Bytes.size());
    std::memcpy(Result.data(), Bytes.data(), Bytes.size());
    return Result;
}

VulkanPipeline::VulkanPipeline(VulkanDevice *InDevice, EPipelineType InType,
                               std::shared_ptr<RPipelineLayout> InLayout,
                               RenderingSignature InRendering,
                               EDynamicStates InDynamicStates,
                               EPrimitiveTopology InPrimitiveTopology,
                               bool InUsesMeshShaders,
                               uint64_t InCacheKey,
                               std::string InDebugName,
                               vk::raii::Pipeline &&InHandle,
                               uint32_t InRayTracingGroupCount)
    : Device(InDevice), Type(InType), Layout(std::move(InLayout)), Rendering(InRendering),
      DynamicStates(InDynamicStates), PrimitiveTopology(InPrimitiveTopology),
      UsesMeshShaders(InUsesMeshShaders), CacheKey(InCacheKey), DebugName(std::move(InDebugName)),
      Handle(std::move(InHandle)), RayTracingGroupCount(InRayTracingGroupCount) {
    NativeHandle = toVoidHandle(static_cast<VkPipeline>(*Handle));
    if (!DebugName.empty()) {
        Device->setDebugName(VK_OBJECT_TYPE_PIPELINE, static_cast<VkPipeline>(*Handle), DebugName);
    }
}

} // namespace pictor::rhi
