// ============================================================================
// ImportedScene.cpp — 静态场景装配实现
// ============================================================================
//
// 装配序(见 ImportedScene.hpp):
//   ① 网格: fromMeshData → registerMesh(共享池上传);
//   ② 贴图: infra::texture::loadFromFile(RGBA8)→ TextureRegistry::registerTexture
//      → waitForTexture(渲染线程 drain 后唤醒; 一次性启动同步);
//   ③ 材质: 按 sponza 材质着色器建模板(BaseColor/Emissive/Params + 三纹理槽)
//      与实例, setTexture 写纹理槽, setVec4 写值槽(待定通道未启用 → 同步落地);
//   ④ 组件: MeshComponent{网格 + RootTransform × 对象变换 + 材质实例}。
//   失败对象/材质降级为告警并继续(缺材质 → 默认材质; 缺贴图 → 跳过该槽)。

#include <mirfak/scene/ImportedScene.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/TextureRegistry.hpp>
#include <mirfak/scene/AssetBridge.hpp>
#include <mirfak/scene/MeshRegistry.hpp>
#include <mirfak/shaders/ShaderManifest.hpp>

#include <infra/asset/texture/ImageFile.hpp>
#include <infra/logger/Logger.hpp>

#include <string_view>
#include <utility>

namespace pictor::mirfak::scene {

DECLARE_LOG_CATEGORY(LogImportedScene, "#27AE60");

namespace {

/** @brief 材质实例参数名(与 sponza 着色器清单/场景材质模型契约一致)。 */
inline constexpr std::string_view ParamBaseColor{"BaseColor"};
inline constexpr std::string_view ParamEmissive{"Emissive"};
inline constexpr std::string_view ParamParams{"Params"};
inline constexpr std::string_view ParamAlbedoTex{"AlbedoTex"};
inline constexpr std::string_view ParamNormalTex{"NormalTex"};
inline constexpr std::string_view ParamMaskTex{"MaskTex"};

/** @brief 贴图开关位(与 sponza.frag 的 Material.Params.x 契约一致)。 */
inline constexpr uint32_t TexFlagAlbedo = 1u << 0;
inline constexpr uint32_t TexFlagNormal = 1u << 1;
inline constexpr uint32_t TexFlagMask   = 1u << 2;

/** @brief 路径拼接(根目录 + MTL 相对路径; Url 规范化由 loadFromFile 承担)。 */
std::string joinPath(std::string const& BaseDir, std::string const& Relative)
{
    if (BaseDir.empty()) {
        return Relative;
    }
    if (!BaseDir.empty() && BaseDir.back() != '/') {
        return BaseDir + "/" + Relative;
    }
    return BaseDir + Relative;
}

/** @brief 加载贴图并注册到纹理注册表(失败返回空名 + 告警)。 */
std::string loadAndRegisterTexture(RenderBackend& Backend,
                                   std::string const& Path, bool SRGB,
                                   std::vector<std::string>& Warnings)
{
    if (Path.empty()) {
        return {};
    }
    auto Image = infra::texture::loadFromFile(Path);
    if (!Image) {
        Warnings.push_back("贴图加载失败: " + Path + " (" + Image.error() + ")");
        return {};
    }
    Backend.textures().registerTexture(Path, Image->Width, Image->Height,
                                       std::move(Image->Pixels), SRGB);
    // 惰性绑定: 返回注册表键(材质按名解析; 纹理创建在渲染线程帧首 drain
    // 落地, MaterialBinder::bind 首次绑定时解析 —— 装配线程不等待)。
    return Path;
}

} // namespace

std::expected<ImportedSceneResult, std::string>
importStaticScene(RenderBackend& Backend,
                  infra::asset::SceneData const& Scene,
                  infra::asset::MtlData const& Materials,
                  ImportedSceneOptions const& Options)
{
    ImportedSceneResult Result;
    Result.Components.reserve(Scene.Objects.size());

    material::MaterialLibrary& MaterialLibrary = Backend.materials();

    for (infra::asset::SceneObject const& Object : Scene.Objects) {
        infra::asset::MtlMaterial const* SourceMaterial = Materials.find(Object.Name);

        // ① 网格上传(共享池; 装配期渲染线程未录制, 与 MeshRegistry 契约一致)。
        MeshHandle MeshHandleValue = Backend.meshes().registerMesh(fromMeshData(Object.Mesh));
        if (!MeshHandleValue.isValid()) {
            Result.Warnings.push_back("网格注册失败: " + Object.Name + "(对象跳过)");
            continue;
        }

        // ② 材质实例(缺材质/建模板失败 → 默认材质兜底)。
        material::MaterialInstanceHandle MaterialInstance{};
        if (SourceMaterial) {
            material::MaterialTemplateHandle Template = MaterialLibrary.createTemplate(
                material::MaterialTemplateDesc{
                    .Name = SourceMaterial->Name,
                    .Shader = "sponza",
                    .Domain = material::EMaterialDomain::Surface,
                    .Params = {
                        {.Name = std::string(ParamBaseColor),
                         .Type = shaders::EParamType::Vec4,
                         .Value = {SourceMaterial->Ka[0], SourceMaterial->Ka[1],
                                   SourceMaterial->Ka[2], 1.0f}},
                        {.Name = std::string(ParamEmissive),
                         .Type = shaders::EParamType::Vec4,
                         .Value = {SourceMaterial->Ke[0], SourceMaterial->Ke[1],
                                   SourceMaterial->Ke[2], 0.0f}},
                        {.Name = std::string(ParamParams),
                         .Type = shaders::EParamType::Vec4,
                         .Value = {0.0f, SourceMaterial->d, 0.0f, 0.0f}},
                        {.Name = std::string(ParamAlbedoTex),
                         .Type = shaders::EParamType::Texture2D},
                        {.Name = std::string(ParamNormalTex),
                         .Type = shaders::EParamType::Texture2D},
                        {.Name = std::string(ParamMaskTex),
                         .Type = shaders::EParamType::Texture2D},
                    },
                });
            if (!Template.isValid()) {
                Result.Warnings.push_back("材质模板创建失败: " + Object.Name);
            } else {
                MaterialInstance = MaterialLibrary.createInstance(Template);
                if (!MaterialInstance.isValid()) {
                    Result.Warnings.push_back("材质实例创建失败: " + Object.Name);
                } else {
                    // ③ 贴图: map_Kd → Albedo(sRGB), map_bump → Normal(线性),
                    //    map_d → Mask(线性); 缺失槽保持未绑定(着色器按开关跳过)。
                    //    按注册表名惰性绑定(装配线程不等待纹理创建)。
                    uint32_t TexFlags = 0;
                    if (!SourceMaterial->MapKd.empty()) {
                        std::string const Albedo = loadAndRegisterTexture(
                            Backend, joinPath(Options.TextureBaseDir, SourceMaterial->MapKd),
                            true, Result.Warnings);
                        if (!Albedo.empty() && MaterialLibrary.setTextureName(
                                                  MaterialInstance, ParamAlbedoTex, Albedo)) {
                            TexFlags |= TexFlagAlbedo;
                        }
                    }
                    if (!SourceMaterial->MapBump.empty()) {
                        std::string const Normal = loadAndRegisterTexture(
                            Backend, joinPath(Options.TextureBaseDir, SourceMaterial->MapBump),
                            false, Result.Warnings);
                        if (!Normal.empty() && MaterialLibrary.setTextureName(
                                                  MaterialInstance, ParamNormalTex, Normal)) {
                            TexFlags |= TexFlagNormal;
                        }
                    }
                    if (!SourceMaterial->MapD.empty()) {
                        std::string const Mask = loadAndRegisterTexture(
                            Backend, joinPath(Options.TextureBaseDir, SourceMaterial->MapD),
                            false, Result.Warnings);
                        if (!Mask.empty() && MaterialLibrary.setTextureName(
                                                MaterialInstance, ParamMaskTex, Mask)) {
                            TexFlags |= TexFlagMask;
                        }
                    }
                    // 开关位写回 Params.x(值槽已有 d 于 y; 同步落地路径)。
                    MaterialLibrary.setVec4(MaterialInstance, ParamParams,
                                            {static_cast<float>(TexFlags), SourceMaterial->d,
                                             0.0f, 0.0f});
                }
            }
        } else {
            Result.Warnings.push_back("对象 '" + Object.Name + "' 无同名材质(默认材质兜底)");
        }

        // ④ 场景组件(RootTransform × 对象局部到世界变换)。
        MeshComponent Component;
        Component.Mesh = MeshHandleValue;
        Component.LocalToWorld = Options.RootTransform * Object.LocalToWorld;
        Component.BaseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        Component.Material = MaterialInstance;
        Component.VisibilityMask = Options.VisibilityMask;
        Component.CastShadow = Options.CastShadow;
        Component.Transparent = false;
        Result.Components.push_back(Component);
    }

    if (Result.Components.empty()) {
        return std::unexpected("静态场景装配: 无可用对象");
    }
    LOG_INFO(LogImportedScene, "静态场景装配完成: {} 网格 / {} 对象(告警 {})",
             Scene.Objects.size(), Result.Components.size(), Result.Warnings.size());
    return Result;
}

} // namespace pictor::mirfak::scene
