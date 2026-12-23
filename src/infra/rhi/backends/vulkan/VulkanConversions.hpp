// VulkanConversions.hpp — Rhi 枚举 → Vulkan 1.0 枚举的映射表.
//
// 只做"逐项映射", 不含对象创建逻辑; 映射不支持的组合返回保守默认值,
// 由调用方(创建路径)检查并给出明确错误.

#pragma once

// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif

// Rhi.hpp 必须先于 vulkan 头(避免 windows.h 宏污染其内容)
#include "Rhi.hpp"

#include <vulkan/vulkan_raii.hpp>

namespace pictor::rhi {

// 原生句柄 → void*(IRHI 约定的 getNativeHandle 返回类型).
// 本头版本中分派型与非分派型句柄都是"指向不完整结构体"的指针,
// 指针/整数统一经 reinterpret_cast 转 uintptr_t.
template <typename HandleType>
[[nodiscard]] inline void *toVoidHandle(HandleType Handle) noexcept {
    return reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(Handle));
}

// ---------------------------------------------------------------------------
// 格式
// ---------------------------------------------------------------------------
[[nodiscard]] inline vk::Format toVkFormat(EFormat Format) noexcept {
    switch (Format) {
        case EFormat::R8_UNorm:           return vk::Format::eR8Unorm;
        case EFormat::RG8_UNorm:          return vk::Format::eR8G8Unorm;
        case EFormat::RGBA8_UNorm:        return vk::Format::eR8G8B8A8Unorm;
        case EFormat::BGRA8_UNorm:        return vk::Format::eB8G8R8A8Unorm;
        case EFormat::RGBA8_sRGB:         return vk::Format::eR8G8B8A8Srgb;
        case EFormat::BGRA8_sRGB:         return vk::Format::eB8G8R8A8Srgb;
        case EFormat::R16_UNorm:          return vk::Format::eR16Unorm;
        case EFormat::R16_SNorm:          return vk::Format::eR16Snorm;
        case EFormat::R16_UInt:           return vk::Format::eR16Uint;
        case EFormat::R16_SInt:           return vk::Format::eR16Sint;
        case EFormat::R16_Float:          return vk::Format::eR16Sfloat;
        case EFormat::RG16_Float:         return vk::Format::eR16G16Sfloat;
        case EFormat::RGBA16_Float:       return vk::Format::eR16G16B16A16Sfloat;
        case EFormat::RGBA16_UNorm:       return vk::Format::eR16G16B16A16Unorm;
        case EFormat::R32_UInt:           return vk::Format::eR32Uint;
        case EFormat::R32_SInt:           return vk::Format::eR32Sint;
        case EFormat::R32_Float:          return vk::Format::eR32Sfloat;
        case EFormat::RG32_Float:         return vk::Format::eR32G32Sfloat;
        case EFormat::RGBA32_Float:       return vk::Format::eR32G32B32A32Sfloat;
        case EFormat::RGB10A2_UNorm:      return vk::Format::eA2B10G10R10UnormPack32;
        case EFormat::R11G11B10_Float:    return vk::Format::eB10G11R11UfloatPack32;
        case EFormat::D16_UNorm:          return vk::Format::eD16Unorm;
        case EFormat::D32_Float:          return vk::Format::eD32Sfloat;
        case EFormat::D24_UNorm_S8_UInt:  return vk::Format::eD24UnormS8Uint;
        case EFormat::D32_Float_S8_UInt:  return vk::Format::eD32SfloatS8Uint;
        case EFormat::S8_UInt:            return vk::Format::eS8Uint;
        case EFormat::BC1_RGBA_UNorm:     return vk::Format::eBc1RgbaUnormBlock;
        case EFormat::BC1_RGBA_sRGB:      return vk::Format::eBc1RgbaSrgbBlock;
        case EFormat::BC2_UNorm:          return vk::Format::eBc2UnormBlock;
        case EFormat::BC2_sRGB:           return vk::Format::eBc2SrgbBlock;
        case EFormat::BC3_UNorm:          return vk::Format::eBc3UnormBlock;
        case EFormat::BC3_sRGB:           return vk::Format::eBc3SrgbBlock;
        case EFormat::BC4_UNorm:          return vk::Format::eBc4UnormBlock;
        case EFormat::BC5_UNorm:          return vk::Format::eBc5UnormBlock;
        case EFormat::BC6H_UFloat:        return vk::Format::eBc6HUfloatBlock;
        case EFormat::BC7_UNorm:          return vk::Format::eBc7UnormBlock;
        case EFormat::BC7_sRGB:           return vk::Format::eBc7SrgbBlock;
        default:                          return vk::Format::eUndefined;
    }
}

[[nodiscard]] inline EFormat fromVkFormat(vk::Format Format) noexcept {
    switch (Format) {
        case vk::Format::eR8Unorm:                return EFormat::R8_UNorm;
        case vk::Format::eR8G8Unorm:              return EFormat::RG8_UNorm;
        case vk::Format::eR8G8B8A8Unorm:          return EFormat::RGBA8_UNorm;
        case vk::Format::eB8G8R8A8Unorm:          return EFormat::BGRA8_UNorm;
        case vk::Format::eR8G8B8A8Srgb:           return EFormat::RGBA8_sRGB;
        case vk::Format::eB8G8R8A8Srgb:           return EFormat::BGRA8_sRGB;
        case vk::Format::eR16Unorm:               return EFormat::R16_UNorm;
        case vk::Format::eR16Snorm:               return EFormat::R16_SNorm;
        case vk::Format::eR16Uint:                return EFormat::R16_UInt;
        case vk::Format::eR16Sint:                return EFormat::R16_SInt;
        case vk::Format::eR16Sfloat:              return EFormat::R16_Float;
        case vk::Format::eR16G16Sfloat:           return EFormat::RG16_Float;
        case vk::Format::eR16G16B16A16Sfloat:     return EFormat::RGBA16_Float;
        case vk::Format::eR16G16B16A16Unorm:      return EFormat::RGBA16_UNorm;
        case vk::Format::eR32Uint:                return EFormat::R32_UInt;
        case vk::Format::eR32Sint:                return EFormat::R32_SInt;
        case vk::Format::eR32Sfloat:              return EFormat::R32_Float;
        case vk::Format::eR32G32Sfloat:           return EFormat::RG32_Float;
        case vk::Format::eR32G32B32A32Sfloat:     return EFormat::RGBA32_Float;
        case vk::Format::eA2B10G10R10UnormPack32: return EFormat::RGB10A2_UNorm;
        case vk::Format::eB10G11R11UfloatPack32:  return EFormat::R11G11B10_Float;
        case vk::Format::eD16Unorm:               return EFormat::D16_UNorm;
        case vk::Format::eD32Sfloat:              return EFormat::D32_Float;
        case vk::Format::eD24UnormS8Uint:         return EFormat::D24_UNorm_S8_UInt;
        case vk::Format::eD32SfloatS8Uint:        return EFormat::D32_Float_S8_UInt;
        case vk::Format::eS8Uint:                 return EFormat::S8_UInt;
        case vk::Format::eBc1RgbaUnormBlock:      return EFormat::BC1_RGBA_UNorm;
        case vk::Format::eBc1RgbaSrgbBlock:       return EFormat::BC1_RGBA_sRGB;
        case vk::Format::eBc2UnormBlock:          return EFormat::BC2_UNorm;
        case vk::Format::eBc2SrgbBlock:           return EFormat::BC2_sRGB;
        case vk::Format::eBc3UnormBlock:          return EFormat::BC3_UNorm;
        case vk::Format::eBc3SrgbBlock:           return EFormat::BC3_sRGB;
        case vk::Format::eBc4UnormBlock:          return EFormat::BC4_UNorm;
        case vk::Format::eBc5UnormBlock:          return EFormat::BC5_UNorm;
        case vk::Format::eBc6HUfloatBlock:        return EFormat::BC6H_UFloat;
        case vk::Format::eBc7UnormBlock:          return EFormat::BC7_UNorm;
        case vk::Format::eBc7SrgbBlock:           return EFormat::BC7_sRGB;
        default:                                  return EFormat::Undefined;
    }
}

[[nodiscard]] inline vk::ColorSpaceKHR toVkColorSpace(EColorSpace Space) noexcept {
    return Space == EColorSpace::ExtendedSRGBLinear ? vk::ColorSpaceKHR::eExtendedSrgbLinearEXT
                                                    : vk::ColorSpaceKHR::eSrgbNonlinear;
}

[[nodiscard]] inline EColorSpace fromVkColorSpace(vk::ColorSpaceKHR Space) noexcept {
    return Space == vk::ColorSpaceKHR::eExtendedSrgbLinearEXT ? EColorSpace::ExtendedSRGBLinear
                                                              : EColorSpace::SRGB_Nonlinear;
}

[[nodiscard]] inline EAdapterType fromVkDeviceType(vk::PhysicalDeviceType Type) noexcept {
    switch (Type) {
        case vk::PhysicalDeviceType::eIntegratedGpu: return EAdapterType::Integrated;
        case vk::PhysicalDeviceType::eDiscreteGpu:   return EAdapterType::Discrete;
        case vk::PhysicalDeviceType::eVirtualGpu:    return EAdapterType::Virtual;
        case vk::PhysicalDeviceType::eCpu:           return EAdapterType::CPU;
        default:                                     return EAdapterType::Other;
    }
}

// ---------------------------------------------------------------------------
// 资源状态 → (访问掩码, 管线阶段, 图像布局) — 见 Rhi.hpp 顶部映射表注释.
// Vulkan 1.0 无 DEPTH_STENCIL_READ_ONLY_OPTIMAL, DepthStencilRead 退化为
// GENERAL + SHADER_READ(FRAGMENT).
// ---------------------------------------------------------------------------
struct VulkanStateMapping {
    vk::AccessFlags        Access{};
    vk::PipelineStageFlags Stage{};
    vk::ImageLayout        Layout{vk::ImageLayout::eUndefined};
};

inline constexpr vk::PipelineStageFlags AllShaderStages =
    vk::PipelineStageFlagBits::eVertexShader | vk::PipelineStageFlagBits::eTessellationControlShader |
    vk::PipelineStageFlagBits::eTessellationEvaluationShader | vk::PipelineStageFlagBits::eGeometryShader |
    vk::PipelineStageFlagBits::eFragmentShader | vk::PipelineStageFlagBits::eComputeShader;

// ReadOnlyDepthLayout: 后端已启用 DepthStencilReadOnlyLayout 能力(maintenance2
// /Vulkan 1.1)时, 深度只读态使用 DEPTH_STENCIL_READ_ONLY_OPTIMAL 布局;
// 否则回退 GENERAL + SHADER_READ(Vulkan 1.0 兼容路径)。评审修复: 此前能力
// 上报却从不消费, 深度只读 pass 恒走 GENERAL。
[[nodiscard]] inline VulkanStateMapping mapResourceState(EResourceState State,
                                                         bool ReadOnlyDepthLayout = false) noexcept {
    switch (State) {
        case EResourceState::Undefined:
            return { {}, vk::PipelineStageFlagBits::eTopOfPipe, vk::ImageLayout::eUndefined };
        case EResourceState::PreInitialized:
            return { vk::AccessFlagBits::eHostWrite, vk::PipelineStageFlagBits::eHost, vk::ImageLayout::ePreinitialized };
        case EResourceState::CopySrc:
            return { vk::AccessFlagBits::eTransferRead, vk::PipelineStageFlagBits::eTransfer, vk::ImageLayout::eTransferSrcOptimal };
        case EResourceState::CopyDst:
            return { vk::AccessFlagBits::eTransferWrite, vk::PipelineStageFlagBits::eTransfer, vk::ImageLayout::eTransferDstOptimal };
        case EResourceState::VertexBuffer:
            return { vk::AccessFlagBits::eVertexAttributeRead, vk::PipelineStageFlagBits::eVertexInput, vk::ImageLayout::eGeneral };
        case EResourceState::IndexBuffer:
            return { vk::AccessFlagBits::eIndexRead, vk::PipelineStageFlagBits::eVertexInput, vk::ImageLayout::eGeneral };
        case EResourceState::UniformBuffer:
            return { vk::AccessFlagBits::eUniformRead, AllShaderStages, vk::ImageLayout::eGeneral };
        case EResourceState::StorageBuffer:
            return { vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite, AllShaderStages, vk::ImageLayout::eGeneral };
        case EResourceState::IndirectArgument:
            return { vk::AccessFlagBits::eIndirectCommandRead, vk::PipelineStageFlagBits::eDrawIndirect, vk::ImageLayout::eGeneral };
        case EResourceState::ColorAttachment:
            return { vk::AccessFlagBits::eColorAttachmentWrite, vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::ImageLayout::eColorAttachmentOptimal };
        case EResourceState::DepthStencilWrite:
            return { vk::AccessFlagBits::eDepthStencilAttachmentWrite,
                     vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
                     vk::ImageLayout::eDepthStencilAttachmentOptimal };
        case EResourceState::DepthStencilRead:
            // 深度只读布局需 maintenance2(Vulkan 1.1 起为核心); 能力未启用时
            // 退化为 GENERAL + SHADER_READ。
            if (ReadOnlyDepthLayout) {
                return { vk::AccessFlagBits::eDepthStencilAttachmentRead,
                         vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
                         vk::ImageLayout::eDepthStencilReadOnlyOptimal };
            }
            return { vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eFragmentShader, vk::ImageLayout::eGeneral };
        case EResourceState::ShaderReadOnly:
            return { vk::AccessFlagBits::eShaderRead, AllShaderStages, vk::ImageLayout::eShaderReadOnlyOptimal };
        case EResourceState::ShaderStorage:
            return { vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite, AllShaderStages, vk::ImageLayout::eGeneral };
        case EResourceState::Present:
            return { {}, vk::PipelineStageFlagBits::eBottomOfPipe, vk::ImageLayout::ePresentSrcKHR };
        case EResourceState::General:
            return { vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite, vk::PipelineStageFlagBits::eAllCommands, vk::ImageLayout::eGeneral };
    }
    return { {}, vk::PipelineStageFlagBits::eTopOfPipe, vk::ImageLayout::eUndefined };
}

// ---------------------------------------------------------------------------
// 着色器阶段 / 管线阶段
// ---------------------------------------------------------------------------
[[nodiscard]] inline vk::ShaderStageFlagBits toVkShaderStage(EShaderStage_t Stage) noexcept;

[[nodiscard]] inline vk::ShaderStageFlags toVkShaderStages(EShaderStage Stages) noexcept {
    vk::ShaderStageFlags Out{};
    // forEachSet: 迭代次数等于置位数(tzcnt + blsr), 而非固定扫描 14 位.
    Stages.forEachSet([&Out](EShaderStage_t Stage) { Out |= toVkShaderStage(Stage); });
    return Out;
}

[[nodiscard]] inline vk::ShaderStageFlagBits toVkShaderStage(EShaderStage_t Stage) noexcept {
    switch (Stage) {
        case EShaderStage_t::Vertex:         return vk::ShaderStageFlagBits::eVertex;
        case EShaderStage_t::Pixel:          return vk::ShaderStageFlagBits::eFragment;
        case EShaderStage_t::Geometry:       return vk::ShaderStageFlagBits::eGeometry;
        case EShaderStage_t::TessControl:    return vk::ShaderStageFlagBits::eTessellationControl;
        case EShaderStage_t::TessEvaluation: return vk::ShaderStageFlagBits::eTessellationEvaluation;
        case EShaderStage_t::Compute:        return vk::ShaderStageFlagBits::eCompute;
        case EShaderStage_t::Mesh:           return vk::ShaderStageFlagBits::eMeshEXT;
        case EShaderStage_t::Task:           return vk::ShaderStageFlagBits::eTaskEXT;
        case EShaderStage_t::RayGeneration:  return vk::ShaderStageFlagBits::eRaygenKHR;
        case EShaderStage_t::AnyHit:         return vk::ShaderStageFlagBits::eAnyHitKHR;
        case EShaderStage_t::ClosestHit:     return vk::ShaderStageFlagBits::eClosestHitKHR;
        case EShaderStage_t::Miss:           return vk::ShaderStageFlagBits::eMissKHR;
        case EShaderStage_t::Intersection:   return vk::ShaderStageFlagBits::eIntersectionKHR;
        case EShaderStage_t::Callable:       return vk::ShaderStageFlagBits::eCallableKHR;
    }
    return vk::ShaderStageFlagBits::eVertex;
}

[[nodiscard]] inline vk::PipelineStageFlags toVkPipelineStages(EShaderStage Stages) noexcept {
    vk::PipelineStageFlags Out{};
    if (Stages.hasAny(EShaderStage_t::Vertex))         Out |= vk::PipelineStageFlagBits::eVertexShader;
    if (Stages.hasAny(EShaderStage_t::Pixel))          Out |= vk::PipelineStageFlagBits::eFragmentShader;
    if (Stages.hasAny(EShaderStage_t::Geometry))       Out |= vk::PipelineStageFlagBits::eGeometryShader;
    if (Stages.hasAny(EShaderStage_t::TessControl))    Out |= vk::PipelineStageFlagBits::eTessellationControlShader;
    if (Stages.hasAny(EShaderStage_t::TessEvaluation)) Out |= vk::PipelineStageFlagBits::eTessellationEvaluationShader;
    if (Stages.hasAny(EShaderStage_t::Compute))        Out |= vk::PipelineStageFlagBits::eComputeShader;
    if (Stages.hasAny(EShaderStage_t::Mesh))           Out |= vk::PipelineStageFlagBits::eMeshShaderEXT;
    if (Stages.hasAny(EShaderStage_t::Task))           Out |= vk::PipelineStageFlagBits::eTaskShaderEXT;
    if (Stages.hasAny(EShaderStage_t::RayGeneration))  Out |= vk::PipelineStageFlagBits::eRayTracingShaderKHR;
    if (Stages.hasAny(EShaderStage_t::AnyHit))         Out |= vk::PipelineStageFlagBits::eRayTracingShaderKHR;
    if (Stages.hasAny(EShaderStage_t::ClosestHit))     Out |= vk::PipelineStageFlagBits::eRayTracingShaderKHR;
    if (Stages.hasAny(EShaderStage_t::Miss))           Out |= vk::PipelineStageFlagBits::eRayTracingShaderKHR;
    if (Stages.hasAny(EShaderStage_t::Intersection))   Out |= vk::PipelineStageFlagBits::eRayTracingShaderKHR;
    if (Stages.hasAny(EShaderStage_t::Callable))       Out |= vk::PipelineStageFlagBits::eRayTracingShaderKHR;
    return Out;
}

// ---------------------------------------------------------------------------
// 缓冲 / 图像
// ---------------------------------------------------------------------------
[[nodiscard]] inline vk::BufferUsageFlags toVkBufferUsage(EBufferUsage Usage) noexcept {
    vk::BufferUsageFlags Out{};
    if (Usage.hasAny(EBufferUsage_t::Vertex))       Out |= vk::BufferUsageFlagBits::eVertexBuffer;
    if (Usage.hasAny(EBufferUsage_t::Index))        Out |= vk::BufferUsageFlagBits::eIndexBuffer;
    if (Usage.hasAny(EBufferUsage_t::Uniform))      Out |= vk::BufferUsageFlagBits::eUniformBuffer;
    if (Usage.hasAny(EBufferUsage_t::Storage))      Out |= vk::BufferUsageFlagBits::eStorageBuffer;
    if (Usage.hasAny(EBufferUsage_t::Indirect))     Out |= vk::BufferUsageFlagBits::eIndirectBuffer;
    if (Usage.hasAny(EBufferUsage_t::TransferSrc))  Out |= vk::BufferUsageFlagBits::eTransferSrc;
    if (Usage.hasAny(EBufferUsage_t::TransferDst))  Out |= vk::BufferUsageFlagBits::eTransferDst;
    if (Usage.hasAny(EBufferUsage_t::UniformTexel)) Out |= vk::BufferUsageFlagBits::eUniformTexelBuffer;
    if (Usage.hasAny(EBufferUsage_t::StorageTexel)) Out |= vk::BufferUsageFlagBits::eStorageTexelBuffer;
    if (Usage.hasAny(EBufferUsage_t::DeviceAddress)) Out |= vk::BufferUsageFlagBits::eShaderDeviceAddress;
    return Out;
}

[[nodiscard]] inline vk::ImageUsageFlags toVkImageUsage(EImageUsage Usage) noexcept {
    vk::ImageUsageFlags Out{};
    if (Usage.hasAny(EImageUsage_t::Sampled))         Out |= vk::ImageUsageFlagBits::eSampled;
    if (Usage.hasAny(EImageUsage_t::Storage))         Out |= vk::ImageUsageFlagBits::eStorage;
    if (Usage.hasAny(EImageUsage_t::Target))          Out |= vk::ImageUsageFlagBits::eColorAttachment;
    if (Usage.hasAny(EImageUsage_t::DepthStencil))    Out |= vk::ImageUsageFlagBits::eDepthStencilAttachment;
    if (Usage.hasAny(EImageUsage_t::TransferSrc))     Out |= vk::ImageUsageFlagBits::eTransferSrc;
    if (Usage.hasAny(EImageUsage_t::TransferDst))     Out |= vk::ImageUsageFlagBits::eTransferDst;
    if (Usage.hasAny(EImageUsage_t::InputAttachment)) Out |= vk::ImageUsageFlagBits::eInputAttachment;
    return Out;
}

[[nodiscard]] inline vk::ImageType toVkImageType(EImageDimension Dim) noexcept {
    switch (Dim) {
        case EImageDimension::Texture1D:
        case EImageDimension::Texture1DArray: return vk::ImageType::e1D;
        case EImageDimension::Texture3D:      return vk::ImageType::e3D;
        default:                              return vk::ImageType::e2D;
    }
}

[[nodiscard]] inline bool isCubeDimension(EImageDimension Dim) noexcept {
    return Dim == EImageDimension::Cube || Dim == EImageDimension::CubeArray;
}

[[nodiscard]] inline vk::ImageViewType toVkImageViewType(EImageDimension Dim) noexcept {
    switch (Dim) {
        case EImageDimension::Texture1D:       return vk::ImageViewType::e1D;
        case EImageDimension::Texture1DArray:  return vk::ImageViewType::e1DArray;
        case EImageDimension::Texture2D:       return vk::ImageViewType::e2D;
        case EImageDimension::Texture2DArray:  return vk::ImageViewType::e2DArray;
        case EImageDimension::Texture3D:       return vk::ImageViewType::e3D;
        case EImageDimension::Cube:            return vk::ImageViewType::eCube;
        case EImageDimension::CubeArray:       return vk::ImageViewType::eCubeArray;
    }
    return vk::ImageViewType::e2D;
}

[[nodiscard]] inline vk::ImageTiling toVkImageTiling(EImageTiling Tiling) noexcept {
    return Tiling == EImageTiling::Linear ? vk::ImageTiling::eLinear : vk::ImageTiling::eOptimal;
}

[[nodiscard]] inline vk::SampleCountFlagBits toVkSampleCount(ESampleCount Count) noexcept {
    switch (Count) {
        case ESampleCount::Count1:  return vk::SampleCountFlagBits::e1;
        case ESampleCount::Count2:  return vk::SampleCountFlagBits::e2;
        case ESampleCount::Count4:  return vk::SampleCountFlagBits::e4;
        case ESampleCount::Count8:  return vk::SampleCountFlagBits::e8;
        case ESampleCount::Count16: return vk::SampleCountFlagBits::e16;
        case ESampleCount::Count32: return vk::SampleCountFlagBits::e32;
        case ESampleCount::Count64: return vk::SampleCountFlagBits::e64;
    }
    return vk::SampleCountFlagBits::e1;
}

[[nodiscard]] inline vk::SharingMode toVkSharingMode(ESharingMode Mode) noexcept {
    return Mode == ESharingMode::Concurrent ? vk::SharingMode::eConcurrent : vk::SharingMode::eExclusive;
}

[[nodiscard]] inline vk::ImageAspectFlags toVkImageAspect(EImageAspect Aspect) noexcept {
    switch (Aspect) {
        case EImageAspect::Color:        return vk::ImageAspectFlagBits::eColor;
        case EImageAspect::Depth:        return vk::ImageAspectFlagBits::eDepth;
        case EImageAspect::Stencil:      return vk::ImageAspectFlagBits::eStencil;
        case EImageAspect::DepthStencil: return vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
    }
    return vk::ImageAspectFlagBits::eColor;
}

// ---------------------------------------------------------------------------
// 顶点 / 输入装配 / 光栅化 / 深度 / 混合
// ---------------------------------------------------------------------------
[[nodiscard]] inline vk::Format toVkVertexFormat(EVertexFormat Format) noexcept {
    switch (Format) {
        case EVertexFormat::Float1:          return vk::Format::eR32Sfloat;
        case EVertexFormat::Float2:          return vk::Format::eR32G32Sfloat;
        case EVertexFormat::Float3:          return vk::Format::eR32G32B32Sfloat;
        case EVertexFormat::Float4:          return vk::Format::eR32G32B32A32Sfloat;
        case EVertexFormat::Half2:           return vk::Format::eR16G16Sfloat;
        case EVertexFormat::Half4:           return vk::Format::eR16G16B16A16Sfloat;
        case EVertexFormat::UInt1:           return vk::Format::eR32Uint;
        case EVertexFormat::UInt2:           return vk::Format::eR32G32Uint;
        case EVertexFormat::UInt3:           return vk::Format::eR32G32B32Uint;
        case EVertexFormat::UInt4:           return vk::Format::eR32G32B32A32Uint;
        case EVertexFormat::SInt1:           return vk::Format::eR32Sint;
        case EVertexFormat::SInt2:           return vk::Format::eR32G32Sint;
        case EVertexFormat::SInt3:           return vk::Format::eR32G32B32Sint;
        case EVertexFormat::SInt4:           return vk::Format::eR32G32B32A32Sint;
        case EVertexFormat::UNorm8x4:        return vk::Format::eR8G8B8A8Unorm;
        case EVertexFormat::UNorm10_10_10_2: return vk::Format::eA2B10G10R10UnormPack32;
        case EVertexFormat::UShort2Norm:     return vk::Format::eR16G16Unorm;
        case EVertexFormat::UShort4Norm:     return vk::Format::eR16G16B16A16Unorm;
    }
    return vk::Format::eUndefined;
}

[[nodiscard]] inline vk::PrimitiveTopology toVkTopology(EPrimitiveTopology Topology) {
    switch (Topology) {
        case EPrimitiveTopology::PointList:     return vk::PrimitiveTopology::ePointList;
        case EPrimitiveTopology::LineList:      return vk::PrimitiveTopology::eLineList;
        case EPrimitiveTopology::LineStrip:     return vk::PrimitiveTopology::eLineStrip;
        case EPrimitiveTopology::TriangleList:  return vk::PrimitiveTopology::eTriangleList;
        case EPrimitiveTopology::TriangleStrip: return vk::PrimitiveTopology::eTriangleStrip;
        case EPrimitiveTopology::PatchList:     return vk::PrimitiveTopology::ePatchList;
        case EPrimitiveTopology::TriangleFan:   break; // Vulkan 不支持, 由创建路径报错
    }
    return vk::PrimitiveTopology::eTriangleList;
}

[[nodiscard]] inline vk::IndexType toVkIndexType(EIndexFormat Format) noexcept {
    return Format == EIndexFormat::UInt32 ? vk::IndexType::eUint32 : vk::IndexType::eUint16;
}

[[nodiscard]] inline vk::PolygonMode toVkPolygonMode(EFillMode Mode) noexcept {
    return Mode == EFillMode::Wireframe ? vk::PolygonMode::eLine : vk::PolygonMode::eFill;
}

[[nodiscard]] inline vk::CullModeFlags toVkCullMode(ECullMode Mode) noexcept {
    switch (Mode) {
        case ECullMode::None:  return vk::CullModeFlagBits::eNone;
        case ECullMode::Front: return vk::CullModeFlagBits::eFront;
        case ECullMode::Back:  return vk::CullModeFlagBits::eBack;
    }
    return vk::CullModeFlagBits::eNone;
}

[[nodiscard]] inline vk::FrontFace toVkFrontFace(EFrontFace Face) noexcept {
    return Face == EFrontFace::Clockwise ? vk::FrontFace::eClockwise : vk::FrontFace::eCounterClockwise;
}

[[nodiscard]] inline vk::CompareOp toVkCompareOp(ECompareOp Op) noexcept {
    switch (Op) {
        case ECompareOp::Never:        return vk::CompareOp::eNever;
        case ECompareOp::Less:         return vk::CompareOp::eLess;
        case ECompareOp::Equal:        return vk::CompareOp::eEqual;
        case ECompareOp::LessEqual:    return vk::CompareOp::eLessOrEqual;
        case ECompareOp::Greater:      return vk::CompareOp::eGreater;
        case ECompareOp::NotEqual:     return vk::CompareOp::eNotEqual;
        case ECompareOp::GreaterEqual: return vk::CompareOp::eGreaterOrEqual;
        case ECompareOp::Always:       return vk::CompareOp::eAlways;
    }
    return vk::CompareOp::eAlways;
}

[[nodiscard]] inline vk::StencilOp toVkStencilOp(EStencilOp Op) noexcept {
    switch (Op) {
        case EStencilOp::Keep:              return vk::StencilOp::eKeep;
        case EStencilOp::Zero:              return vk::StencilOp::eZero;
        case EStencilOp::Replace:           return vk::StencilOp::eReplace;
        case EStencilOp::IncrementAndClamp: return vk::StencilOp::eIncrementAndClamp;
        case EStencilOp::DecrementAndClamp: return vk::StencilOp::eDecrementAndClamp;
        case EStencilOp::Invert:            return vk::StencilOp::eInvert;
        case EStencilOp::IncrementAndWrap:  return vk::StencilOp::eIncrementAndWrap;
        case EStencilOp::DecrementAndWrap:  return vk::StencilOp::eDecrementAndWrap;
    }
    return vk::StencilOp::eKeep;
}

[[nodiscard]] inline vk::BlendFactor toVkBlendFactor(EBlendFactor Factor) noexcept {
    switch (Factor) {
        case EBlendFactor::Zero:                    return vk::BlendFactor::eZero;
        case EBlendFactor::One:                     return vk::BlendFactor::eOne;
        case EBlendFactor::SrcColor:                return vk::BlendFactor::eSrcColor;
        case EBlendFactor::OneMinusSrcColor:        return vk::BlendFactor::eOneMinusSrcColor;
        case EBlendFactor::SrcAlpha:                return vk::BlendFactor::eSrcAlpha;
        case EBlendFactor::OneMinusSrcAlpha:        return vk::BlendFactor::eOneMinusSrcAlpha;
        case EBlendFactor::DstColor:                return vk::BlendFactor::eDstColor;
        case EBlendFactor::OneMinusDstColor:        return vk::BlendFactor::eOneMinusDstColor;
        case EBlendFactor::DstAlpha:                return vk::BlendFactor::eDstAlpha;
        case EBlendFactor::OneMinusDstAlpha:        return vk::BlendFactor::eOneMinusDstAlpha;
        case EBlendFactor::SrcAlphaSaturate:        return vk::BlendFactor::eSrcAlphaSaturate;
        case EBlendFactor::ConstantColor:           return vk::BlendFactor::eConstantColor;
        case EBlendFactor::OneMinusConstantColor:   return vk::BlendFactor::eOneMinusConstantColor;
        case EBlendFactor::ConstantAlpha:           return vk::BlendFactor::eConstantAlpha;
        case EBlendFactor::OneMinusConstantAlpha:   return vk::BlendFactor::eOneMinusConstantAlpha;
    }
    return vk::BlendFactor::eOne;
}

[[nodiscard]] inline vk::BlendOp toVkBlendOp(EBlendOp Op) noexcept {
    switch (Op) {
        case EBlendOp::Add:             return vk::BlendOp::eAdd;
        case EBlendOp::Subtract:        return vk::BlendOp::eSubtract;
        case EBlendOp::ReverseSubtract: return vk::BlendOp::eReverseSubtract;
        case EBlendOp::Min:             return vk::BlendOp::eMin;
        case EBlendOp::Max:             return vk::BlendOp::eMax;
    }
    return vk::BlendOp::eAdd;
}

[[nodiscard]] inline vk::LogicOp toVkLogicOp(ELogicOp Op) noexcept {
    switch (Op) {
        case ELogicOp::Clear:         return vk::LogicOp::eClear;
        case ELogicOp::And:           return vk::LogicOp::eAnd;
        case ELogicOp::AndReverse:    return vk::LogicOp::eAndReverse;
        case ELogicOp::Copy:          return vk::LogicOp::eCopy;
        case ELogicOp::AndInverted:   return vk::LogicOp::eAndInverted;
        case ELogicOp::NoOp:          return vk::LogicOp::eNoOp;
        case ELogicOp::Xor:           return vk::LogicOp::eXor;
        case ELogicOp::Or:            return vk::LogicOp::eOr;
        case ELogicOp::Nor:           return vk::LogicOp::eNor;
        case ELogicOp::Equivalent:    return vk::LogicOp::eEquivalent;
        case ELogicOp::Invert:        return vk::LogicOp::eInvert;
        case ELogicOp::OrReverse:     return vk::LogicOp::eOrReverse;
        case ELogicOp::CopyInverted:  return vk::LogicOp::eCopyInverted;
        case ELogicOp::OrInverted:    return vk::LogicOp::eOrInverted;
        case ELogicOp::Nand:          return vk::LogicOp::eNand;
        case ELogicOp::Set:           return vk::LogicOp::eSet;
    }
    return vk::LogicOp::eCopy;
}

[[nodiscard]] inline vk::ColorComponentFlags toVkColorWriteMask(EColorWriteMask Mask) noexcept {
    vk::ColorComponentFlags Out{};
    if (Mask.hasAny(EColorWriteMask_t::R)) Out |= vk::ColorComponentFlagBits::eR;
    if (Mask.hasAny(EColorWriteMask_t::G)) Out |= vk::ColorComponentFlagBits::eG;
    if (Mask.hasAny(EColorWriteMask_t::B)) Out |= vk::ColorComponentFlagBits::eB;
    if (Mask.hasAny(EColorWriteMask_t::A)) Out |= vk::ColorComponentFlagBits::eA;
    return Out;
}

// ---------------------------------------------------------------------------
// 采样器 / 描述符 / 查询 / 呈现
// ---------------------------------------------------------------------------
[[nodiscard]] inline vk::Filter toVkFilter(EFilterMode Mode) noexcept {
    return Mode == EFilterMode::Nearest ? vk::Filter::eNearest : vk::Filter::eLinear;
}

[[nodiscard]] inline vk::SamplerMipmapMode toVkMipmapMode(EFilterMode Mode) noexcept {
    return Mode == EFilterMode::Nearest ? vk::SamplerMipmapMode::eNearest : vk::SamplerMipmapMode::eLinear;
}

[[nodiscard]] inline vk::SamplerAddressMode toVkAddressMode(ESamplerAddressMode Mode) noexcept {
    switch (Mode) {
        case ESamplerAddressMode::Repeat:           return vk::SamplerAddressMode::eRepeat;
        case ESamplerAddressMode::MirroredRepeat:   return vk::SamplerAddressMode::eMirroredRepeat;
        case ESamplerAddressMode::ClampToEdge:      return vk::SamplerAddressMode::eClampToEdge;
        case ESamplerAddressMode::ClampToBorder:    return vk::SamplerAddressMode::eClampToBorder;
        case ESamplerAddressMode::MirrorClampToEdge: return vk::SamplerAddressMode::eMirrorClampToEdge;
    }
    return vk::SamplerAddressMode::eRepeat;
}

[[nodiscard]] inline vk::BorderColor toVkBorderColor(EBorderColor Color) noexcept {
    switch (Color) {
        case EBorderColor::FloatTransparentBlack: return vk::BorderColor::eFloatTransparentBlack;
        case EBorderColor::FloatOpaqueBlack:      return vk::BorderColor::eFloatOpaqueBlack;
        case EBorderColor::FloatOpaqueWhite:      return vk::BorderColor::eFloatOpaqueWhite;
        case EBorderColor::IntTransparentBlack:   return vk::BorderColor::eIntTransparentBlack;
        case EBorderColor::IntOpaqueBlack:        return vk::BorderColor::eIntOpaqueBlack;
        case EBorderColor::IntOpaqueWhite:        return vk::BorderColor::eIntOpaqueWhite;
    }
    return vk::BorderColor::eFloatOpaqueBlack;
}

[[nodiscard]] inline vk::DescriptorType toVkDescriptorType(EDescriptorType Type) noexcept {
    switch (Type) {
        case EDescriptorType::Sampler:                return vk::DescriptorType::eSampler;
        case EDescriptorType::CombinedImageSampler:   return vk::DescriptorType::eCombinedImageSampler;
        case EDescriptorType::SampledImage:           return vk::DescriptorType::eSampledImage;
        case EDescriptorType::StorageImage:           return vk::DescriptorType::eStorageImage;
        case EDescriptorType::UniformTexelBuffer:     return vk::DescriptorType::eUniformTexelBuffer;
        case EDescriptorType::StorageTexelBuffer:     return vk::DescriptorType::eStorageTexelBuffer;
        case EDescriptorType::UniformBuffer:          return vk::DescriptorType::eUniformBuffer;
        case EDescriptorType::StorageBuffer:          return vk::DescriptorType::eStorageBuffer;
        case EDescriptorType::DynamicUniformBuffer:   return vk::DescriptorType::eUniformBufferDynamic;
        case EDescriptorType::DynamicStorageBuffer:   return vk::DescriptorType::eStorageBufferDynamic;
        case EDescriptorType::InputAttachment:        return vk::DescriptorType::eInputAttachment;
    }
    return vk::DescriptorType::eUniformBuffer;
}

[[nodiscard]] inline vk::QueryType toVkQueryType(EQueryType Type) noexcept {
    switch (Type) {
        case EQueryType::Timestamp:          return vk::QueryType::eTimestamp;
        case EQueryType::Occlusion:          return vk::QueryType::eOcclusion;
        case EQueryType::PipelineStatistics: return vk::QueryType::ePipelineStatistics;
    }
    return vk::QueryType::eTimestamp;
}

[[nodiscard]] inline vk::QueryPipelineStatisticFlags toVkPipelineStatistics(EPipelineStatistics Stats) noexcept {
    vk::QueryPipelineStatisticFlags Out{};
    if (Stats.hasAny(EPipelineStatistic_t::InputAssemblyVertices))     Out |= vk::QueryPipelineStatisticFlagBits::eInputAssemblyVertices;
    if (Stats.hasAny(EPipelineStatistic_t::InputAssemblyPrimitives))   Out |= vk::QueryPipelineStatisticFlagBits::eInputAssemblyPrimitives;
    if (Stats.hasAny(EPipelineStatistic_t::VertexShaderInvocations))   Out |= vk::QueryPipelineStatisticFlagBits::eVertexShaderInvocations;
    if (Stats.hasAny(EPipelineStatistic_t::GeometryShaderInvocations)) Out |= vk::QueryPipelineStatisticFlagBits::eGeometryShaderInvocations;
    if (Stats.hasAny(EPipelineStatistic_t::GeometryShaderPrimitives))  Out |= vk::QueryPipelineStatisticFlagBits::eGeometryShaderPrimitives;
    if (Stats.hasAny(EPipelineStatistic_t::ClippingInvocations))       Out |= vk::QueryPipelineStatisticFlagBits::eClippingInvocations;
    if (Stats.hasAny(EPipelineStatistic_t::ClippingPrimitives))        Out |= vk::QueryPipelineStatisticFlagBits::eClippingPrimitives;
    if (Stats.hasAny(EPipelineStatistic_t::PixelShaderInvocations))    Out |= vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations;
    if (Stats.hasAny(EPipelineStatistic_t::TessControlShaderPatches))  Out |= vk::QueryPipelineStatisticFlagBits::eTessellationControlShaderPatches;
    if (Stats.hasAny(EPipelineStatistic_t::TessEvalShaderInvocations)) Out |= vk::QueryPipelineStatisticFlagBits::eTessellationEvaluationShaderInvocations;
    if (Stats.hasAny(EPipelineStatistic_t::ComputeShaderInvocations))  Out |= vk::QueryPipelineStatisticFlagBits::eComputeShaderInvocations;
    return Out;
}

[[nodiscard]] inline vk::PresentModeKHR toVkPresentMode(EPresentMode Mode) noexcept {
    switch (Mode) {
        case EPresentMode::Immediate:   return vk::PresentModeKHR::eImmediate;
        case EPresentMode::Fifo:        return vk::PresentModeKHR::eFifo;
        case EPresentMode::FifoRelaxed: return vk::PresentModeKHR::eFifoRelaxed;
        case EPresentMode::Mailbox:     return vk::PresentModeKHR::eMailbox;
    }
    return vk::PresentModeKHR::eFifo;
}

[[nodiscard]] inline EPresentMode fromVkPresentMode(vk::PresentModeKHR Mode) noexcept {
    switch (Mode) {
        case vk::PresentModeKHR::eImmediate:   return EPresentMode::Immediate;
        case vk::PresentModeKHR::eFifo:        return EPresentMode::Fifo;
        case vk::PresentModeKHR::eFifoRelaxed: return EPresentMode::FifoRelaxed;
        case vk::PresentModeKHR::eMailbox:     return EPresentMode::Mailbox;
        default:                               return EPresentMode::Fifo;
    }
}

[[nodiscard]] inline vk::AttachmentLoadOp toVkLoadOp(ELoadOp Op) noexcept {
    switch (Op) {
        case ELoadOp::Load:     return vk::AttachmentLoadOp::eLoad;
        case ELoadOp::Clear:    return vk::AttachmentLoadOp::eClear;
        case ELoadOp::DontCare: return vk::AttachmentLoadOp::eDontCare;
    }
    return vk::AttachmentLoadOp::eDontCare;
}

[[nodiscard]] inline vk::AttachmentStoreOp toVkStoreOp(EStoreOp Op) noexcept {
    return Op == EStoreOp::Store ? vk::AttachmentStoreOp::eStore : vk::AttachmentStoreOp::eDontCare;
}

// 顶点输入速率
[[nodiscard]] inline vk::VertexInputRate toVkVertexInputRate(EVertexInputRate Rate) noexcept {
    return Rate == EVertexInputRate::PerInstance ? vk::VertexInputRate::eInstance : vk::VertexInputRate::eVertex;
}

} // namespace pictor::rhi
