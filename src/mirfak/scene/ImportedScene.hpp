#pragma once
// ============================================================================
// ImportedScene.hpp — 静态场景装配: 资产 IR → mirfak 网格/材质/场景组件
// ============================================================================
//
// [定位]
//   资产管线解出的 SceneData(每对象名 = 材质名, 见 ObjTranslator v2)与
//   MtlData(材质库)在此装配为渲染侧实体:
//     * 每对象: fromMeshData 转 PrimitiveMesh → MeshRegistry 注册;
//     * 每材质: 按 Sponza 材质着色器(sponza, 自 GLSL 翻译)建模板/实例,
//       map_Kd → AlbedoTex(sRGB)、map_bump → NormalTex(线性)、map_d →
//       MaskTex(线性, alpha 测试); Ka/Kd 乘入 BaseColor, d 进入 Params.y
//       (不透明度乘数);
//     * 纹理经 TextureRegistry 注册, 材质槽按注册表名惰性绑定
//       (MaterialBinder::bind 在渲染线程首次绑定时解析; 纹理创建在渲染
//       线程帧首 drain 落地) —— 装配线程不等待纹理就绪, 无启动同步点。
//   本模块负责 IO(infra::texture 解码)与设备侧注册的编排, 是"引擎层"
//   能力: 游戏只传 IR 与选项, 不触碰 RHI 与材质系统细节。
//
// [线程契约] 装配须在渲染线程未录制时调用(与 MeshRegistry 同契约:
//   启动期/帧间)。纹理创建/名字落地发生在渲染线程帧首(drain + applyPending
//   + bind), 与装配互不阻塞。

#include <infra/asset/material/MtlData.hpp>
#include <infra/asset/scene/SceneData.hpp>
#include <infra/common/Export.hpp>
#include <infra/math/Transform.hpp>

#include <mirfak/material/Material.hpp>
#include <mirfak/scene/Scene.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace pictor::mirfak {

class RenderBackend;

namespace scene {

/** @brief 装配选项。 */
struct ImportedSceneOptions
{
    infra::Transform RootTransform{};        // 施加于全部对象的全局变换(如 Sponza 0.01 缩放)
    std::string TextureBaseDir;              // 贴图解析根目录(通常 = MTL 所在目录)
    bool CastShadow{true};                   // 网格实例是否投射阴影
    uint8_t VisibilityMask{0xFF};            // 相机掩码
    uint16_t RenderGroup{0};                 // 渲染分组
};

/** @brief 装配结果(句柄归属各注册表: 网格 MeshRegistry, 材质 MaterialLibrary)。 */
struct ImportedSceneResult
{
    std::vector<MeshComponent> Components;   // 按 SceneData 对象序, 可直接并入场景
    std::vector<std::string> Warnings;       // 非致命告警(缺贴图/缺材质等)
};

/**
 * @brief 装配静态场景(每对象名 = 材质名; 材质库按名查找)。
 * @return 失败返回错误消息(调用方决定回退策略)。
 * @note 跨 DLL 消费(路径 A 的 Game.dll), 须带核心导出宏
 */
[[nodiscard]] PICTOR_CORE_API std::expected<ImportedSceneResult, std::string>
importStaticScene(RenderBackend& Backend,
                  infra::asset::SceneData const& Scene,
                  infra::asset::MtlData const& Materials,
                  ImportedSceneOptions const& Options);

} // namespace scene
} // namespace pictor::mirfak
