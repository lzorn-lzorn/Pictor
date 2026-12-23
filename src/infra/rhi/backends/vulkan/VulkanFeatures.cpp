// VulkanFeatures.cpp — 渐进特性协商实现.

#include "VulkanFeatures.hpp"

#include <cstring>

namespace pictor::rhi {

void VulkanFeatureSet::detect(const vk::raii::PhysicalDevice &PhysicalDevice) {
    DeviceApiVersion = PhysicalDevice.getProperties().apiVersion;
    AvailableExtensions = PhysicalDevice.enumerateDeviceExtensionProperties();

    const bool Has11 = DeviceApiVersion >= VK_API_VERSION_1_1;
    HasProps2 = Has11 || hasExtension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

    // 核心特性 + 版本特性结构一次性查询(驱动跳过未知 sType, 恒安全)
    if (HasProps2) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceVulkan11Features,
                                                 vk::PhysicalDeviceVulkan12Features,
                                                 vk::PhysicalDeviceVulkan13Features>();
        CoreSupported = Chain.get<vk::PhysicalDeviceFeatures2>().features;
        F11 = Chain.get<vk::PhysicalDeviceVulkan11Features>();
        F12 = Chain.get<vk::PhysicalDeviceVulkan12Features>();
        F13 = Chain.get<vk::PhysicalDeviceVulkan13Features>();
    } else {
        CoreSupported = PhysicalDevice.getFeatures();
    }

    // 扩展特性结构: 扩展存在才查询
    const bool Core13 = DeviceApiVersion >= VK_API_VERSION_1_3;
    const bool Core12 = DeviceApiVersion >= VK_API_VERSION_1_2;

    if (HasProps2 && hasExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceMeshShaderFeaturesEXT>();
        FMeshShader = Chain.get<vk::PhysicalDeviceMeshShaderFeaturesEXT>();
    }
    if (HasProps2 && hasExtension(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT>();
        FExtendedDynamicState = Chain.get<vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT>();
    }
    if (HasProps2 && hasExtension(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceExtendedDynamicState2FeaturesEXT>();
        FExtendedDynamicState2 = Chain.get<vk::PhysicalDeviceExtendedDynamicState2FeaturesEXT>();
    }
    if (HasProps2 && hasExtension(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>();
        FVertexInputDynamic = Chain.get<vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>();
    }
    if (HasProps2 && hasExtension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceAccelerationStructureFeaturesKHR>();
        FAccelerationStructure = Chain.get<vk::PhysicalDeviceAccelerationStructureFeaturesKHR>();
    }
    if (HasProps2 && hasExtension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceRayTracingPipelineFeaturesKHR>();
        FRayTracingPipeline = Chain.get<vk::PhysicalDeviceRayTracingPipelineFeaturesKHR>();
    }
    if (HasProps2 && hasExtension(VK_KHR_RAY_QUERY_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceRayQueryFeaturesKHR>();
        FRayQuery = Chain.get<vk::PhysicalDeviceRayQueryFeaturesKHR>();
    }
    // 核心版本未覆盖、走扩展路径的特性结构(1.0~1.2 驱动)
    if (HasProps2 && !Core13 && hasExtension(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceDynamicRenderingFeatures>();
        FDynamicRendering = Chain.get<vk::PhysicalDeviceDynamicRenderingFeatures>();
    }
    if (HasProps2 && !Core13 && hasExtension(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceSynchronization2Features>();
        FSynchronization2 = Chain.get<vk::PhysicalDeviceSynchronization2Features>();
    }
    if (HasProps2 && !Core12 && hasExtension(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceTimelineSemaphoreFeatures>();
        FTimelineSemaphore = Chain.get<vk::PhysicalDeviceTimelineSemaphoreFeatures>();
    }
    if (HasProps2 && !Core12 && hasExtension(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceDescriptorIndexingFeatures>();
        FDescriptorIndexing = Chain.get<vk::PhysicalDeviceDescriptorIndexingFeatures>();
    }
    if (HasProps2 && !Has11 && hasExtension(VK_KHR_MULTIVIEW_EXTENSION_NAME)) {
        auto Chain = PhysicalDevice.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                 vk::PhysicalDeviceMultiviewFeatures>();
        FMultiview = Chain.get<vk::PhysicalDeviceMultiviewFeatures>();
    }

    // ---- 启用位: 核心版本优先, 否则同名扩展 ----
    EnableDynamicRendering = Core13
        ? F13.dynamicRendering
        : FDynamicRendering.dynamicRendering;
    EnableSynchronization2 = Core13
        ? F13.synchronization2
        : FSynchronization2.synchronization2;
    EnableTimelineSemaphore = Core12
        ? F12.timelineSemaphore
        : FTimelineSemaphore.timelineSemaphore;
    EnableDescriptorIndexing = Core12
        ? F12.descriptorIndexing
        : (FDescriptorIndexing.descriptorBindingPartiallyBound &&
           FDescriptorIndexing.descriptorBindingVariableDescriptorCount &&
           FDescriptorIndexing.runtimeDescriptorArray);
    EnableMultiview = (DeviceApiVersion >= VK_API_VERSION_1_1)
        ? F11.multiview
        : FMultiview.multiview;
    EnableMeshShader = FMeshShader.meshShader;
    // 扩展动态状态 1/2 未进核心(1.3 亦无), 恒走 EXT 结构
    EnableExtendedDynamicState = FExtendedDynamicState.extendedDynamicState;
    EnableExtendedDynamicState2 = FExtendedDynamicState2.extendedDynamicState2;
    if (EnableExtendedDynamicState2 && !EnableExtendedDynamicState) {
        EnableExtendedDynamicState2 = false;   // EDS2 依赖 EDS1
    }
    EnableVertexInputDynamic = FVertexInputDynamic.vertexInputDynamicState;
    // 光追: 参考实现要求 1.2 + bufferDeviceAddress + deferred host ops 一并启用
    const bool DeferredHostOps = hasExtension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    EnableAccelerationStructure = FAccelerationStructure.accelerationStructure &&
                                  (DeviceApiVersion >= VK_API_VERSION_1_2) &&
                                  F12.bufferDeviceAddress && DeferredHostOps;
    EnableRayTracingPipeline = FRayTracingPipeline.rayTracingPipeline && EnableAccelerationStructure;
    EnableRayQuery = FRayQuery.rayQuery && EnableAccelerationStructure;
    EnableHdrMetadata = hasExtension(VK_EXT_HDR_METADATA_EXTENSION_NAME);

    buildFeatureChain();
}

bool VulkanFeatureSet::hasExtension(const char *Name) const noexcept {
    for (const auto &Ext : AvailableExtensions) {
        if (std::strcmp(Ext.extensionName, Name) == 0) {
            return true;
        }
    }
    return false;
}

void VulkanFeatureSet::buildFeatureChain() {
    const bool Core13 = DeviceApiVersion >= VK_API_VERSION_1_3;
    const bool Core12 = DeviceApiVersion >= VK_API_VERSION_1_2;
    const bool Core11 = DeviceApiVersion >= VK_API_VERSION_1_1;

    const void *Head = nullptr;
    auto Link = [&Head](auto &Struct) {
        Struct.pNext = const_cast<void *>(Head);
        Head = &Struct;
    };

    // 重要: 查询得到的特性结构含"支持位", 链入 vkCreateDevice 前必须清零,
    // 只保留实际启用的位(否则支持位会被当作启用位一并提交, 触发 VUID 联动约束);
    // 用显式值构造清零以保留默认 sType(不能用 memset, 会把 sType 一并抹掉)
    F11 = vk::PhysicalDeviceVulkan11Features();
    F12 = vk::PhysicalDeviceVulkan12Features();
    F13 = vk::PhysicalDeviceVulkan13Features();
    FMultiview = vk::PhysicalDeviceMultiviewFeatures();
    FDynamicRendering = vk::PhysicalDeviceDynamicRenderingFeatures();
    FSynchronization2 = vk::PhysicalDeviceSynchronization2Features();
    FTimelineSemaphore = vk::PhysicalDeviceTimelineSemaphoreFeatures();
    FDescriptorIndexing = vk::PhysicalDeviceDescriptorIndexingFeatures();
    FMeshShader = vk::PhysicalDeviceMeshShaderFeaturesEXT();
    FExtendedDynamicState = vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT();
    FExtendedDynamicState2 = vk::PhysicalDeviceExtendedDynamicState2FeaturesEXT();
    FVertexInputDynamic = vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT();
    FAccelerationStructure = vk::PhysicalDeviceAccelerationStructureFeaturesKHR();
    FRayTracingPipeline = vk::PhysicalDeviceRayTracingPipelineFeaturesKHR();
    FRayQuery = vk::PhysicalDeviceRayQueryFeaturesKHR();

    // 置启用位(结构与链同时)
    if (Core13) {
        F13.dynamicRendering = EnableDynamicRendering;
        F13.synchronization2 = EnableSynchronization2;
        if (F13.dynamicRendering || F13.synchronization2) {
            Link(F13);
        }
    } else {
        FDynamicRendering.dynamicRendering = EnableDynamicRendering;
        FSynchronization2.synchronization2 = EnableSynchronization2;
        if (EnableDynamicRendering) Link(FDynamicRendering);
        if (EnableSynchronization2) Link(FSynchronization2);
    }
    FExtendedDynamicState.extendedDynamicState = EnableExtendedDynamicState;
    FExtendedDynamicState2.extendedDynamicState2 = EnableExtendedDynamicState2;
    if (EnableExtendedDynamicState) Link(FExtendedDynamicState);
    if (EnableExtendedDynamicState2) Link(FExtendedDynamicState2);

    if (Core12) {
        F12.timelineSemaphore = EnableTimelineSemaphore;
        F12.descriptorIndexing = EnableDescriptorIndexing;
        F12.bufferDeviceAddress = EnableAccelerationStructure;
        if (F12.timelineSemaphore || F12.descriptorIndexing || F12.bufferDeviceAddress) {
            Link(F12);
        }
    } else {
        FTimelineSemaphore.timelineSemaphore = EnableTimelineSemaphore;
        FDescriptorIndexing.descriptorBindingPartiallyBound = EnableDescriptorIndexing;
        FDescriptorIndexing.descriptorBindingVariableDescriptorCount = EnableDescriptorIndexing;
        FDescriptorIndexing.runtimeDescriptorArray = EnableDescriptorIndexing;
        if (EnableTimelineSemaphore) Link(FTimelineSemaphore);
        if (EnableDescriptorIndexing) Link(FDescriptorIndexing);
    }

    if (Core11) {
        F11.multiview = EnableMultiview;
        if (F11.multiview) {
            Link(F11);
        }
    } else {
        FMultiview.multiview = EnableMultiview;
        if (EnableMultiview) {
            Link(FMultiview);
        }
    }

    FMeshShader.meshShader = EnableMeshShader;
    if (EnableMeshShader) Link(FMeshShader);

    FVertexInputDynamic.vertexInputDynamicState = EnableVertexInputDynamic;
    if (EnableVertexInputDynamic) Link(FVertexInputDynamic);

    FAccelerationStructure.accelerationStructure = EnableAccelerationStructure;
    FRayTracingPipeline.rayTracingPipeline = EnableRayTracingPipeline;
    FRayQuery.rayQuery = EnableRayQuery;
    if (EnableAccelerationStructure) Link(FAccelerationStructure);
    if (EnableRayTracingPipeline) Link(FRayTracingPipeline);
    if (EnableRayQuery) Link(FRayQuery);

    FeatureChainHead = Head;
}

std::vector<const char *> VulkanFeatureSet::buildEnabledExtensions() const {
    std::vector<const char *> Extensions;
    Extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);   // 恒首位

    const bool Core13 = DeviceApiVersion >= VK_API_VERSION_1_3;
    const bool Core12 = DeviceApiVersion >= VK_API_VERSION_1_2;
    const bool Core11 = DeviceApiVersion >= VK_API_VERSION_1_1;

    if (EnableDynamicRendering && !Core13) Extensions.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
    if (EnableSynchronization2 && !Core13) Extensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
    if (EnableTimelineSemaphore && !Core12) Extensions.push_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
    if (EnableDescriptorIndexing && !Core12) Extensions.push_back(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
    if (EnableMultiview && !Core11) Extensions.push_back(VK_KHR_MULTIVIEW_EXTENSION_NAME);
    if (EnableMeshShader) Extensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
    if (EnableExtendedDynamicState) Extensions.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
    if (EnableExtendedDynamicState2) Extensions.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
    if (EnableVertexInputDynamic) Extensions.push_back(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
    if (EnableAccelerationStructure) {
        Extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        Extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    }
    if (EnableRayTracingPipeline) Extensions.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
    if (EnableRayQuery) Extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
    if (EnableHdrMetadata) Extensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    return Extensions;
}

vk::PhysicalDeviceFeatures VulkanFeatureSet::buildCoreFeatures() const {
    // 精选 1.0 核心子集(参考实现清单 + logicOp/multiViewport 支撑能力承诺):
    // 只启用"查询到支持"的位; 引擎必备项由 RHI 在 buildCoreFeatures 结果上叠加.
    vk::PhysicalDeviceFeatures Out{};
    Out.geometryShader = CoreSupported.geometryShader;
    Out.tessellationShader = CoreSupported.tessellationShader;
    Out.fillModeNonSolid = CoreSupported.fillModeNonSolid;
    Out.wideLines = CoreSupported.wideLines;
    Out.depthClamp = CoreSupported.depthClamp;
    Out.depthBounds = CoreSupported.depthBounds;
    // 评审修复: 三特性此前漏启用 —— writeBackTo 却读取它们 → 恒报 false,
    // 引擎误禁用 BC 压缩纹理/深度偏置钳制/精确遮挡查询。
    Out.depthBiasClamp = CoreSupported.depthBiasClamp;
    Out.occlusionQueryPrecise = CoreSupported.occlusionQueryPrecise;
    Out.textureCompressionBC = CoreSupported.textureCompressionBC;
    Out.sampleRateShading = CoreSupported.sampleRateShading;
    Out.samplerAnisotropy = CoreSupported.samplerAnisotropy;
    Out.alphaToOne = CoreSupported.alphaToOne;
    Out.independentBlend = CoreSupported.independentBlend;
    Out.pipelineStatisticsQuery = CoreSupported.pipelineStatisticsQuery;
    Out.logicOp = CoreSupported.logicOp;
    Out.multiViewport = CoreSupported.multiViewport;
    return Out;
}

void VulkanFeatureSet::writeBackTo(DeviceFeatures &Features, BackendCapabilities &Capabilities) const {
    const vk::PhysicalDeviceFeatures CoreEnabled = buildCoreFeatures();
    Features.GeometryShader = CoreEnabled.geometryShader == VK_TRUE;
    Features.TessellationShader = CoreEnabled.tessellationShader == VK_TRUE;
    Features.DepthClamp = CoreEnabled.depthClamp == VK_TRUE;
    Features.DepthBiasClamp = CoreEnabled.depthBiasClamp == VK_TRUE;
    Features.FillModeNonSolid = CoreEnabled.fillModeNonSolid == VK_TRUE;
    Features.WideLines = CoreEnabled.wideLines == VK_TRUE;
    Features.SampleRateShading = CoreEnabled.sampleRateShading == VK_TRUE;
    Features.AlphaToOne = CoreEnabled.alphaToOne == VK_TRUE;
    Features.IndependentBlend = CoreEnabled.independentBlend == VK_TRUE;
    Features.SamplerAnisotropy = CoreEnabled.samplerAnisotropy == VK_TRUE;
    Features.TextureCompressionBC = CoreEnabled.textureCompressionBC == VK_TRUE;
    Features.PipelineStatisticsQuery = CoreEnabled.pipelineStatisticsQuery == VK_TRUE;
    Features.OcclusionQueryPrecise = CoreEnabled.occlusionQueryPrecise == VK_TRUE;
    Features.ComputeShader = true;

    Capabilities.ExplicitBarriers = true;
    Capabilities.PipelineObjects = true;
    Capabilities.Subpasses = true;
    Capabilities.PushConstantsNative = true;
    Capabilities.SecondaryCommandLists = true;
    Capabilities.Events = true;
    Capabilities.QueryResultCopyToBuffer = true;
    Capabilities.PipelineCache = true;
    Capabilities.SpecializationConstants = true;
    Capabilities.IndependentBlend = Features.IndependentBlend;
    Capabilities.LogicOp = CoreEnabled.logicOp == VK_TRUE;
    Capabilities.DepthBounds = CoreEnabled.depthBounds == VK_TRUE;
    Capabilities.MultiViewport = CoreEnabled.multiViewport == VK_TRUE;
    Capabilities.DepthStencilReadOnlyLayout = DeviceApiVersion >= VK_API_VERSION_1_1;

    Capabilities.DynamicRendering = EnableDynamicRendering;
    Capabilities.Synchronization2 = EnableSynchronization2;
    Capabilities.TimelineSemaphores = EnableTimelineSemaphore;
    Capabilities.DescriptorIndexing = EnableDescriptorIndexing;
    Capabilities.MeshShader = EnableMeshShader;
    Capabilities.ExtendedDynamicState = EnableExtendedDynamicState;
    Capabilities.VertexInputDynamicState = EnableVertexInputDynamic;
    Capabilities.RayTracing = EnableRayTracingPipeline;
    Capabilities.AccelerationStructure = EnableAccelerationStructure;
    Capabilities.RayQuery = EnableRayQuery;
    Capabilities.HdrMetadata = EnableHdrMetadata;
}

} // namespace pictor::rhi
