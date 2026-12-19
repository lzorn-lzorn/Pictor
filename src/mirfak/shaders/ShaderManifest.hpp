#pragma once
// ============================================================================
// ShaderManifest.hpp — 着色器清单(参数模式 + 绑定布局)
// ============================================================================
//
// 内建着色器的清单在 C++ 内手写(与 HLSL 源一一对应); 生产管线后续用
// 构建期 SPIR-V 反射生成同名结构(serde 序列化), 运行时读取路径不变。
// 清单描述:
//   Params       —— uniform 参数表(名字 → 类型/偏移/大小/可见阶段)
//   LayoutEntries—— 各 Set 的绑定布局(直接映射 rhi::BindGroupLayoutEntry)
//   PushConstant —— push constant 大小与可见阶段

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
inline constexpr std::string_view UIRectShader{"ui_rect"};
inline constexpr std::string_view BlitShader{"blit"};

} // namespace pictor::mirfak::shaders
