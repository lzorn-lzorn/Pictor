// VulkanRHI.cpp — 实例 / 表面(代际)/ 适配器枚举与评分 / 设备创建.

#include "VulkanRHI.hpp"
#include "VulkanDevice.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

#if defined(VK_USE_PLATFORM_WIN32_KHR)
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
#endif

namespace pictor::rhi {

namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(vk::DebugUtilsMessageSeverityFlagBitsEXT Severity,
                                             vk::DebugUtilsMessageTypeFlagsEXT /*Type*/,
                                             const vk::DebugUtilsMessengerCallbackDataEXT *Data, void *) {
    if (Severity >= vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
        std::fprintf(stderr, "[vulkan] %s\n", Data->pMessage);
    }
    return VK_FALSE;
}

struct QueueFamilySet {
    uint32_t Graphics = QueueFamilyIgnored;
    uint32_t Compute  = QueueFamilyIgnored;
    uint32_t Copy     = QueueFamilyIgnored;
    uint32_t Present  = QueueFamilyIgnored;
};

QueueFamilySet findQueueFamilies(const vk::raii::PhysicalDevice &PD, const vk::raii::SurfaceKHR *Surface) {
    QueueFamilySet Out;
    const auto Families = PD.getQueueFamilyProperties();
    for (uint32_t F = 0; F < Families.size(); ++F) {
        if (Families[F].queueFlags & vk::QueueFlagBits::eGraphics) {
            Out.Graphics = F;
            break;
        }
    }
    if (Out.Graphics == QueueFamilyIgnored) {
        return Out;   // 无图形队列: 不可用
    }
    for (uint32_t F = 0; F < Families.size(); ++F) {
        if (F != Out.Graphics && (Families[F].queueFlags & vk::QueueFlagBits::eCompute)) {
            Out.Compute = F;
            break;
        }
    }
    for (uint32_t F = 0; F < Families.size(); ++F) {
        if (F != Out.Graphics && F != Out.Compute && (Families[F].queueFlags & vk::QueueFlagBits::eTransfer)) {
            Out.Copy = F;
            break;
        }
    }
    if (Out.Compute == QueueFamilyIgnored) Out.Compute = Out.Graphics;
    if (Out.Copy == QueueFamilyIgnored) Out.Copy = Out.Graphics;
    // 无窗口(headless)模式没有表面: 呈现族退化为图形族, 呈现能力检查由
    // 调用方跳过 —— 离线渲染不创建交换链, 该族仅作占位记录.
    if (Surface != nullptr && PD.getSurfaceSupportKHR(Out.Graphics, *Surface)) {
        Out.Present = Out.Graphics;
    } else if (Surface != nullptr) {
        for (uint32_t F = 0; F < Families.size(); ++F) {
            if (PD.getSurfaceSupportKHR(F, *Surface)) {
                Out.Present = F;
                break;
            }
        }
    }
    if (Out.Present == QueueFamilyIgnored) Out.Present = Out.Graphics;
    return Out;
}

uint64_t getDeviceLocalMemorySize(const vk::raii::PhysicalDevice &PD) {
    uint64_t MaxSize = 0;
    const auto MemProps = PD.getMemoryProperties();
    for (uint32_t I = 0; I < MemProps.memoryHeapCount; ++I) {
        if (MemProps.memoryHeaps[I].flags & vk::MemoryHeapFlagBits::eDeviceLocal) {
            MaxSize = std::max(MaxSize, MemProps.memoryHeaps[I].size);
        }
    }
    return MaxSize;
}

} // namespace

VulkanRHI::VulkanRHI(uint32_t InRequestedApiVersion) : RequestedVersion(InRequestedApiVersion) {
    // Context->Loader 在构造中加载 vulkan-1.dll; 驱动缺失时抛出, 由调用方捕获.
}

VulkanRHI::~VulkanRHI() {
    Messenger.reset();   // 先于 Instance 析构
    Context.reset();
}

void VulkanRHI::initialize(const void *NativeWindowHandle) {
    if (Initialized) {
        return;
    }
    // headless: 句柄为空表示无窗口设备(离线渲染) —— 跳过表面创建,
    // 适配器枚举与设备创建不依赖呈现能力(见 findQueueFamilies 的
    // Surface == nullptr 分支).
    createInstance();
    if (NativeWindowHandle != nullptr) {
        createSurface(NativeWindowHandle);
    }
    enumerateAdapters();
    Initialized = true;
}

void VulkanRHI::createInstance() {
    auto &Loader = Context->Loader;

    // 实例版本: 显式请求值, 或自动 = min(驱动, 1.3)
    uint32_t DriverVersion = 0;
    try {
        DriverVersion = Loader.enumerateInstanceVersion();   // 返回 uint32_t
    } catch (...) {
        DriverVersion = VK_API_VERSION_1_0;   // 加载器过旧: 按 1.0 处理
    }
    if (RequestedVersion != 0) {
        ApiVersion = std::min(RequestedVersion, DriverVersion);
    } else {
        ApiVersion = std::min(DriverVersion, VK_API_VERSION_1_3);
    }
    BackendVersion = 100 + 10 * VK_API_VERSION_MINOR(ApiVersion);

    // 实例扩展: surface 扩展按平台 + 可选增强
    std::vector<const char *> Extensions = { VK_KHR_SURFACE_EXTENSION_NAME };
#if defined(VK_USE_PLATFORM_WIN32_KHR)
    Extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
    Extensions.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
#elif defined(VK_USE_PLATFORM_METAL_EXT)
    Extensions.push_back(VK_EXT_METAL_SURFACE_EXTENSION_NAME);
#else
    throw std::runtime_error("VulkanRHI: 当前平台没有可用的窗口 surface 扩展");
#endif

    bool EnableValidation = false;
#ifndef NDEBUG
    for (const auto &Layer : Loader.enumerateInstanceLayerProperties()) {
        if (std::strcmp(Layer.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
            EnableValidation = true;
            break;
        }
    }
#endif
    const char *ValidationLayer = "VK_LAYER_KHRONOS_validation";
    if (EnableValidation) {
        Extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    // 可用则启用宽色彩空间协商(VK_EXT_swapchain_colorspace)
    for (const auto &Ext : Loader.enumerateInstanceExtensionProperties()) {
        if (std::strcmp(Ext.extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == 0) {
            Extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
            break;
        }
    }

    vk::ApplicationInfo AppInfo("Pictor", VK_MAKE_VERSION(1, 0, 0), "Pictor", VK_MAKE_VERSION(1, 0, 0), ApiVersion);
    vk::InstanceCreateInfo CreateInfo({}, &AppInfo,
                                      EnableValidation ? 1u : 0u,
                                      EnableValidation ? &ValidationLayer : nullptr,
                                      static_cast<uint32_t>(Extensions.size()), Extensions.data());
    Context->Instance = vk::raii::Instance(Loader, CreateInfo);

    if (EnableValidation) {
        vk::DebugUtilsMessengerCreateInfoEXT MessengerInfo(
            {}, vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning | vk::DebugUtilsMessageSeverityFlagBitsEXT::eError,
            vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral | vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
                vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance,
            &DebugCallback);
        Messenger = std::make_unique<vk::raii::DebugUtilsMessengerEXT>(
            Context->Instance.createDebugUtilsMessengerEXT(MessengerInfo));
    }
}

void VulkanRHI::createSurface(const void *NativeWindowHandle) {
    auto State = std::make_shared<VulkanSurfaceState>();
    State->Instance = &Context->Instance;
#if defined(VK_USE_PLATFORM_WIN32_KHR)
    vk::Win32SurfaceCreateInfoKHR Info({}, GetModuleHandleW(nullptr),
                                       reinterpret_cast<HWND>(const_cast<void *>(NativeWindowHandle)));
    State->Handle = Context->Instance.createWin32SurfaceKHR(Info);
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
    vk::AndroidSurfaceCreateInfoKHR Info({}, reinterpret_cast<ANativeWindow *>(const_cast<void *>(NativeWindowHandle)));
    State->Handle = Context->Instance.createAndroidSurfaceKHR(Info);
#elif defined(VK_USE_PLATFORM_METAL_EXT)
    vk::MetalSurfaceCreateInfoEXT Info({}, reinterpret_cast<const CAMetalLayer *>(NativeWindowHandle));
    State->Handle = Context->Instance.createMetalSurfaceEXT(Info);
#endif
    State->Generation = Context->NextSurfaceGeneration++;
    Context->Surface = std::move(State);
}

bool VulkanRHI::recoverSurface(const void *NativeWindowHandle) {
    if (!Initialized || Context->isDeviceLost()) {
        return false;
    }
    if (!NativeWindowHandle) {
        return false;
    }
    try {
        createSurface(NativeWindowHandle);
        if (!Context->PhysicalDevices.empty() &&
            !Context->PhysicalDevices[RecommendedAdapter].getSurfaceSupportKHR(
                Context->PresentQueueFamilyIndex, *Context->Surface->Handle)) {
            return false;
        }
        return true;
    } catch (const vk::DeviceLostError &) {
        Context->markDeviceLost();
        return false;
    } catch (const vk::SystemError &Error) {
        if (Error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost)) {
            Context->markDeviceLost();
        }
        return false;
    } catch (...) {
        return false;
    }
}

int VulkanRHI::scoreDevice(const vk::raii::PhysicalDevice &PD) {
    int Score = 0;
    const auto Props = PD.getProperties();
    switch (Props.deviceType) {
        case vk::PhysicalDeviceType::eDiscreteGpu:   Score += 1000; break;
        case vk::PhysicalDeviceType::eIntegratedGpu: Score += 500;  break;
        case vk::PhysicalDeviceType::eVirtualGpu:    Score += 200;  break;
        case vk::PhysicalDeviceType::eCpu:           Score += 100;  break;
        default:                                     break;
    }
    Score += static_cast<int>(getDeviceLocalMemorySize(PD) / (1024 * 1024));
    bool HasGraphics = false, HasCompute = false, HasSeparateCompute = false;
    for (const auto &QF : PD.getQueueFamilyProperties()) {
        if (QF.queueFlags & vk::QueueFlagBits::eGraphics) HasGraphics = true;
        if (QF.queueFlags & vk::QueueFlagBits::eCompute) HasCompute = true;
        if ((QF.queueFlags & vk::QueueFlagBits::eCompute) && !(QF.queueFlags & vk::QueueFlagBits::eGraphics)) {
            HasSeparateCompute = true;
        }
    }
    if (HasGraphics && HasCompute) Score += 100;
    if (HasSeparateCompute) Score += 50;
    const uint32_t Version = Props.apiVersion;
    if (Version >= VK_API_VERSION_1_3) Score += 300;
    else if (Version >= VK_API_VERSION_1_2) Score += 150;
    return Score;
}

void VulkanRHI::enumerateAdapters() {
    Adapters.clear();
    Context->PhysicalDevices.clear();

    std::vector<vk::raii::PhysicalDevice> Filtered;
    std::vector<AdapterInfo> Infos;
    int BestScore = -1;

    for (auto &PD : Context->Instance.enumeratePhysicalDevices()) {
        auto Families = findQueueFamilies(PD, Context->Surface ? &Context->Surface->Handle : nullptr);
        if (Families.Graphics == QueueFamilyIgnored) {
            continue;
        }
        const auto Props = PD.getProperties();
        AdapterInfo A;
        A.Name = std::string(Props.deviceName.data());
        A.Type = fromVkDeviceType(Props.deviceType);
        A.VendorId = Props.vendorID;
        A.DeviceId = Props.deviceID;
        for (const auto &Heap : PD.getMemoryProperties().memoryHeaps) {
            if (Heap.flags & vk::MemoryHeapFlagBits::eDeviceLocal) {
                A.DedicatedVideoMemoryBytes += Heap.size;
            }
        }
        A.GraphicsQueueFamily = Families.Graphics;
        A.ComputeQueueFamily = Families.Compute;
        A.CopyQueueFamily = Families.Copy;
        A.PresentQueueFamily = Families.Present;

    const int Score = scoreDevice(PD);
        if (Score > BestScore) {            BestScore = Score;
            RecommendedAdapter = static_cast<uint32_t>(Filtered.size());
        }
        Filtered.push_back(std::move(PD));
        Infos.push_back(std::move(A));
    }
    Context->PhysicalDevices = std::move(Filtered);
    Adapters = std::move(Infos);
}

std::shared_ptr<RDevice> VulkanRHI::createDevice(uint32_t AdapterIndex, const DeviceRequirements &Requirements) {
    if (!Initialized || AdapterIndex >= Context->PhysicalDevices.size()) {
        std::fprintf(stderr, "[vulkan] createDevice: RHI 未初始化或适配器索引 %u 越界\n", AdapterIndex);
        return nullptr;
    }
    auto &PD = Context->PhysicalDevices[AdapterIndex];

    // 1. 必备: VK_KHR_swapchain(仅窗口模式; headless 无表面, 跳过该要求)
    if (Context->Surface) {
        bool HasSwapchain = false;
        for (const auto &Ext : PD.enumerateDeviceExtensionProperties()) {
            if (std::strcmp(Ext.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
                HasSwapchain = true;
                break;
            }
        }
        if (!HasSwapchain) {
            std::fprintf(stderr, "[vulkan] 设备不支持 VK_KHR_swapchain\n");
            return nullptr;
        }
    }

    // 2. 特性协商(1.0 基线 + 按需启用)
    auto &FeatureSet = Context->FeatureSet;
    FeatureSet.detect(PD);
    const vk::PhysicalDeviceFeatures Supported = PD.getFeatures();
    vk::PhysicalDeviceFeatures Enable = FeatureSet.buildCoreFeatures();

    // 3. 必备特性检查(对照硬件支持; 必备位并入启用集)
    const auto &ReqF = Requirements.RequiredFeatures;
    auto CheckFeature = [&](bool Needed, bool HasSupport, const char *Name, VkBool32 &Target) -> bool {
        if (!Needed) return true;
        if (!HasSupport) {
            std::fprintf(stderr, "[vulkan] 必备特性 '%s' 不受支持\n", Name);
            return false;
        }
        Target = VK_TRUE;
        return true;
    };
    if (!CheckFeature(ReqF.GeometryShader, Supported.geometryShader, "geometryShader", Enable.geometryShader)) return nullptr;
    if (!CheckFeature(ReqF.TessellationShader, Supported.tessellationShader, "tessellationShader", Enable.tessellationShader)) return nullptr;
    if (!CheckFeature(ReqF.DepthClamp, Supported.depthClamp, "depthClamp", Enable.depthClamp)) return nullptr;
    if (!CheckFeature(ReqF.DepthBiasClamp, Supported.depthBiasClamp, "depthBiasClamp", Enable.depthBiasClamp)) return nullptr;
    if (!CheckFeature(ReqF.FillModeNonSolid, Supported.fillModeNonSolid, "fillModeNonSolid", Enable.fillModeNonSolid)) return nullptr;
    if (!CheckFeature(ReqF.WideLines, Supported.wideLines, "wideLines", Enable.wideLines)) return nullptr;
    if (!CheckFeature(ReqF.SampleRateShading, Supported.sampleRateShading, "sampleRateShading", Enable.sampleRateShading)) return nullptr;
    if (!CheckFeature(ReqF.AlphaToOne, Supported.alphaToOne, "alphaToOne", Enable.alphaToOne)) return nullptr;
    if (!CheckFeature(ReqF.IndependentBlend, Supported.independentBlend, "independentBlend", Enable.independentBlend)) return nullptr;
    if (!CheckFeature(ReqF.SamplerAnisotropy, Supported.samplerAnisotropy, "samplerAnisotropy", Enable.samplerAnisotropy)) return nullptr;
    if (!CheckFeature(ReqF.TextureCompressionBC, Supported.textureCompressionBC, "textureCompressionBC", Enable.textureCompressionBC)) return nullptr;
    if (!CheckFeature(ReqF.PipelineStatisticsQuery, Supported.pipelineStatisticsQuery, "pipelineStatisticsQuery", Enable.pipelineStatisticsQuery)) return nullptr;
    if (!CheckFeature(ReqF.OcclusionQueryPrecise, Supported.occlusionQueryPrecise, "occlusionQueryPrecise", Enable.occlusionQueryPrecise)) return nullptr;
    // ComputeShader: Vulkan 无特性开关, 恒可用

    // 4. 队列族 + 能力(以协商结果 + 拓扑为准)
    auto Families = findQueueFamilies(PD, Context->Surface ? &Context->Surface->Handle : nullptr);
    BackendCapabilities Caps{};
    Caps.MultipleQueues = (Families.Compute != Families.Graphics) || (Families.Copy != Families.Graphics);
    Caps.AsyncCompute = (Families.Compute != Families.Graphics);
    Caps.MemoryAliasing = true;   // transient heap + placed 已实现
    Caps.PresentMailbox = [&] {
        if (!Context->Surface) {
            return false;   // headless: 无呈现能力
        }
        for (const auto &Mode : PD.getSurfacePresentModesKHR(*Context->Surface->Handle)) {
            if (Mode == vk::PresentModeKHR::eMailbox) return true;
        }
        return false;
    }();
    FeatureSet.writeBackTo(Context->EnabledFeatures, Caps);

    // 5. 必备能力检查
    const auto &ReqC = Requirements.RequiredCapabilities;
    struct CapCheck { bool Req, Have; const char *Name; };
    const CapCheck Checks[] = {
        { ReqC.ExplicitBarriers, Caps.ExplicitBarriers, "ExplicitBarriers" },
        { ReqC.PipelineObjects, Caps.PipelineObjects, "PipelineObjects" },
        { ReqC.MultipleQueues, Caps.MultipleQueues, "MultipleQueues" },
        { ReqC.AsyncCompute, Caps.AsyncCompute, "AsyncCompute" },
        { ReqC.TimelineSemaphores, Caps.TimelineSemaphores, "TimelineSemaphores" },
        { ReqC.Subpasses, Caps.Subpasses, "Subpasses" },
        { ReqC.MemoryAliasing, Caps.MemoryAliasing, "MemoryAliasing" },
        { ReqC.PushConstantsNative, Caps.PushConstantsNative, "PushConstantsNative" },
        { ReqC.SecondaryCommandLists, Caps.SecondaryCommandLists, "SecondaryCommandLists" },
        { ReqC.Events, Caps.Events, "Events" },
        { ReqC.QueryResultCopyToBuffer, Caps.QueryResultCopyToBuffer, "QueryResultCopyToBuffer" },
        { ReqC.PipelineCache, Caps.PipelineCache, "PipelineCache" },
        { ReqC.SpecializationConstants, Caps.SpecializationConstants, "SpecializationConstants" },
        { ReqC.IndependentBlend, Caps.IndependentBlend, "IndependentBlend" },
        { ReqC.LogicOp, Caps.LogicOp, "LogicOp" },
        { ReqC.DepthBounds, Caps.DepthBounds, "DepthBounds" },
        { ReqC.MultiViewport, Caps.MultiViewport, "MultiViewport" },
        { ReqC.PresentMailbox, Caps.PresentMailbox, "PresentMailbox" },
        { ReqC.DepthStencilReadOnlyLayout, Caps.DepthStencilReadOnlyLayout, "DepthStencilReadOnlyLayout" },
        { ReqC.DynamicRendering, Caps.DynamicRendering, "DynamicRendering" },
        { ReqC.Synchronization2, Caps.Synchronization2, "Synchronization2" },
        { ReqC.DescriptorIndexing, Caps.DescriptorIndexing, "DescriptorIndexing" },
        { ReqC.MeshShader, Caps.MeshShader, "MeshShader" },
        { ReqC.ExtendedDynamicState, Caps.ExtendedDynamicState, "ExtendedDynamicState" },
        { ReqC.VertexInputDynamicState, Caps.VertexInputDynamicState, "VertexInputDynamicState" },
        { ReqC.RayTracing, Caps.RayTracing, "RayTracing" },
        { ReqC.AccelerationStructure, Caps.AccelerationStructure, "AccelerationStructure" },
        { ReqC.RayQuery, Caps.RayQuery, "RayQuery" },
        { ReqC.HdrMetadata, Caps.HdrMetadata, "HdrMetadata" },
    };
    for (const auto &C : Checks) {
        if (C.Req && !C.Have) {
            std::fprintf(stderr, "[vulkan] 必备能力 '%s' 不受支持(适配器 %u)\n", C.Name, AdapterIndex);
            return nullptr;
        }
    }

    // 6. 创建设备(显式 apiVersion 与实例一致; 修正"未设置导致特性链失效"的隐患)
    const float Priority = 1.0f;
    std::vector<vk::DeviceQueueCreateInfo> QueueInfos;
    QueueInfos.push_back({{}, Families.Graphics, 1, &Priority});
    if (Families.Compute != Families.Graphics) QueueInfos.push_back({{}, Families.Compute, 1, &Priority});
    if (Families.Copy != Families.Graphics && Families.Copy != Families.Compute) {
        QueueInfos.push_back({{}, Families.Copy, 1, &Priority});
    }
    const auto EnabledExtensions = FeatureSet.buildEnabledExtensions();
    const void *FeatureChainHead = FeatureSet.buildFeatureChainHead();
    vk::ApplicationInfo DeviceAppInfo("Pictor", VK_MAKE_VERSION(1, 0, 0), "Pictor", VK_MAKE_VERSION(1, 0, 0), ApiVersion);
    vk::DeviceCreateInfo DeviceInfo({}, QueueInfos, {}, EnabledExtensions, &Enable, FeatureChainHead);
    try {
        Context->Device = PD.createDevice(DeviceInfo);
    } catch (const std::exception &E) {
        std::fprintf(stderr, "[vulkan] 创建设备失败: %s\n", E.what());
        return nullptr;
    }
    Context->EnabledCapabilities = Caps;
    FeatureSet.writeBackTo(Context->EnabledFeatures, Context->EnabledCapabilities);    Context->GraphicsQueueFamilyIndex = Families.Graphics;
    Context->ComputeQueueFamilyIndex = Families.Compute;
    Context->CopyQueueFamilyIndex = Families.Copy;
    Context->PresentQueueFamilyIndex = Families.Present;

    try {
        return std::make_shared<VulkanDevice>(Context, AdapterIndex, Adapters[AdapterIndex]);
    } catch (const std::exception &E) {
        std::fprintf(stderr, "[vulkan] 构造 VulkanDevice 失败: %s\n", E.what());
        return nullptr;
    }
}

} // namespace pictor::rhi
