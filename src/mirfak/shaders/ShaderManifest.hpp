#pragma once
// ============================================================================
// ShaderManifest.hpp — 着色器清单(参数模式 + 绑定布局)
// ============================================================================
//
// 内建着色器的清单数据由构建期 ShaderReflect 从 SPIR-V 反射生成
// (ShaderManifest.generated.inc, 接线见 cmake/MirfakShaders.cmake; 注册表见
// ShaderManifest.cpp), 本头只保留数据结构与查找接口, 运行时读取路径不变。
// 清单描述:
//   Params       —— uniform 参数表(名字 → 类型/偏移/大小/可见阶段)
//   LayoutEntries—— set0 绑定布局(直接映射 rhi::BindGroupLayoutEntry)
//   PushConstant —— push constant 大小与可见阶段
//
// 已知契约: rhi::BindGroupLayoutEntry 无 Set 字段(头文件已冻结),
// 因此 LayoutEntries 只登记 set0; 其余 set(如 ui_rect 的 set1 采样器)
// 由所属 Pass 直接绑定, 反射工具在生成文件的注释中记录对应关系。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace pictor::mirfak::shaders {

enum class EParamType : uint8_t
{
    Float, Vec2, Vec3, Vec4, Mat4,
    Int, UInt, Bool,
    Texture2D, TextureCube, Sampler, StorageBuffer,
};

// ---- 参数分类(P1 材质契约: 值类进 UBO, 绑定类进 BindGroup) ----
/** @brief 绑定类参数(纹理/采样器/存储缓冲): 不进 UBO, Offset/Size 恒 0。 */
[[nodiscard]] constexpr bool isBindingParam(EParamType Type) noexcept
{
    switch (Type) {
        case EParamType::Texture2D:
        case EParamType::TextureCube:
        case EParamType::Sampler:
        case EParamType::StorageBuffer:
            return true;
        default:
            return false;
    }
}

/** @brief 值类参数(标量/向量/矩阵): 打包进实例 UBO。 */
[[nodiscard]] constexpr bool isValueParam(EParamType Type) noexcept
{
    return !isBindingParam(Type);
}

/** @brief 可写入材质纹理槽的参数(纹理/采样器)。 */
[[nodiscard]] constexpr bool isTextureParam(EParamType Type) noexcept
{
    switch (Type) {
        case EParamType::Texture2D:
        case EParamType::TextureCube:
        case EParamType::Sampler:
            return true;
        default:
            return false;
    }
}

struct ManifestParam
{
    std::string Name;
    EParamType  Type{EParamType::Float};
    uint32_t    Offset{0};          // uniform 段内字节偏移(按清单顺序打包)
    uint32_t    Size{0};
    uint32_t    Set{0}, Binding{0};
    rhi::EShaderStage Stages{};     // 参数可见阶段
};

struct ShaderManifest
{
    std::vector<ManifestParam> Params;
    std::vector<rhi::BindGroupLayoutEntry> LayoutEntries;
    uint32_t PushConstantSize{0};
    rhi::EShaderStage PushConstantStages{};

    /** @brief 按名字查 uniform 参数(找不到返回 nullptr)。 */
    [[nodiscard]] ManifestParam const* findParam(std::string_view Name) const noexcept;
};

/** @brief 按 (名字, 阶段) 查内建着色器清单(无则 nullptr)。 */
[[nodiscard]] ShaderManifest const* findBuiltinManifest(std::string_view Name);

// ---- 内建着色器名(注册表键) ----
inline constexpr std::string_view SceneUnlitShader{"scene_unlit"};
inline constexpr std::string_view SceneLineShader{"scene_line"};   // 调试线(push 模式)
inline constexpr std::string_view UIRectShader{"ui_rect"};
inline constexpr std::string_view BlitShader{"blit"};
inline constexpr std::string_view SceneDepthShader{"scene_depth"};
inline constexpr std::string_view BloomBrightShader{"bloom_bright"};
inline constexpr std::string_view BloomBlurShader{"bloom_blur"};
inline constexpr std::string_view BloomCompositeShader{"bloom_composite"};
inline constexpr std::string_view CullShader{"cull"};             // GPU 视锥剔除(compute)
inline constexpr std::string_view ClusterShader{"cluster"};       // 前向+灯光聚类(compute)

} // namespace pictor::mirfak::shaders
