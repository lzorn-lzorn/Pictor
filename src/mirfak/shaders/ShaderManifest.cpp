// ============================================================================
// ShaderManifest.cpp — 内建着色器清单注册表与查找
// ============================================================================
//
// 清单数据不再手写: 由构建期工具 ShaderReflect 从 HLSL 经 DXC 编译出的
// SPIR-V 反射生成(ShaderManifest.generated.inc, 接线见 cmake/MirfakShaders.cmake),
// 消除清单与 HLSL 源的人工同步漂移。本文件只保留:
//   * 生成清单的包含点与注册表(键 = 内建着色器名);
//   * findParam / findBuiltinManifest 查找实现。
//
// 生成规则(见 ShaderReflect.cpp 文件头):
//   * Params           —— 全部 UBO 成员(名字/类型/偏移/大小/set/binding);
//                        可见阶段 = 成员被使用的阶段, 无使用则回退声明阶段;
//   * LayoutEntries    —— 仅 set0 绑定(rhi::BindGroupLayoutEntry 无 Set 字段,
//                        头文件已冻结); set≠0 由所属 Pass 直接绑定(生成文件
//                        注释记录, 如 ui_rect 的 set1 合成图像采样器);
//   * PushConstantSize —— push constant 结构大小(与 render::SceneObjectPush /
//                        ui::UIPushConstants 对齐, 由反射保证一致)。
//
// 契约缺口说明: 材质系统(v1)只管理 set0 的实例 UBO; ui_rect 的 set1 采样器
// 由 UI Pass 按 UIShaderLayout 契约直接绑定, 故不在 LayoutEntries 中出现。

#include <mirfak/shaders/ShaderManifest.hpp>

namespace pictor::mirfak::shaders {

namespace {

// ---------------------------------------------------------------------------
// 本段已由 ShaderReflect 生成维护, 手工修改会被覆盖!
// 提供 GeneratedSceneUnlitManifest() / GeneratedUIRectManifest() /
// GeneratedBlitManifest() / GeneratedSceneDepthManifest() /
// GeneratedBloomBrightManifest() / GeneratedBloomBlurManifest() /
// GeneratedBloomCompositeManifest() / GeneratedCullManifest() /
// GeneratedClusterManifest() / GeneratedSceneLineManifest() 十条清单(内容 =
// HLSL 源经 DXC 编译出的 SPIR-V 的反射结果, 每条函数头注释含入口点/绑定/
// 接口/push constant 汇总)。
// 需要调整清单请修改 shaders/hlsl/ 源或 ShaderReflect 生成规则。
// ---------------------------------------------------------------------------
#include "ShaderManifest.generated.inc"

} // namespace

ManifestParam const* ShaderManifest::findParam(std::string_view Name) const noexcept
{
    for (ManifestParam const& Param : Params) {
        if (Param.Name == Name) {
            return &Param;
        }
    }
    return nullptr;
}

ShaderManifest const* findBuiltinManifest(std::string_view Name)
{
    // 内建清单注册表: 键为着色器名(与 ShaderSources.cpp 的内建着色器名一致)。
    // 条目为函数局部静态, 保证首次使用前完成动态初始化(含 std::vector)。
    struct Entry {
        std::string_view Name;
        ShaderManifest   Manifest;
    };
    static Entry const Entries[] = {
        { SceneUnlitShader,     GeneratedSceneUnlitManifest() },
        { SceneLineShader,      GeneratedSceneLineManifest() },
        { SponzaShader,         GeneratedSponzaManifest() },
        { RainShader,           GeneratedRainManifest() },
        { UIRectShader,         GeneratedUIRectManifest() },
        { BlitShader,           GeneratedBlitManifest() },
        { SceneDepthShader,     GeneratedSceneDepthManifest() },
        { BloomBrightShader,    GeneratedBloomBrightManifest() },
        { BloomBlurShader,      GeneratedBloomBlurManifest() },
        { BloomCompositeShader, GeneratedBloomCompositeManifest() },
        { CullShader,           GeneratedCullManifest() },
        { ClusterShader,        GeneratedClusterManifest() },
    };
    for (Entry const& E : Entries) {
        if (E.Name == Name) {
            return &E.Manifest;
        }
    }
    return nullptr;
}

} // namespace pictor::mirfak::shaders
