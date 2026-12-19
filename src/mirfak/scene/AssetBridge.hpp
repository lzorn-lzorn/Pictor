#pragma once
// ============================================================================
// AssetBridge.hpp — infra::asset 网格/场景 IR → mirfak 场景网格(mirfak/scene)
// ============================================================================
//
// [职责]
//   导入管线的网格中间表示(MeshData/SceneData, 见 infra/asset)是通用 CPU
//   结构; 渲染侧消费前经本桥接转成 PrimitiveMesh 再交 MeshRegistry 上传。
//   桥接是纯转换(无 IO、无注册表): 引擎/游戏在拿到 Asset 解码结果后调用。
//
// [v1 布局映射]
//   MeshVertex(位置+法线+UV) → VertexPositionNormalColor(位置+法线+颜色):
//   UV 通道在 v1 顶点布局中不存在, 顶点色置白; 布局升级后此处补 UV 映射。

#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/scene/SceneData.hpp>
#include <infra/math/Transform.hpp>

#include <mirfak/scene/Primitives.hpp>

#include <vector>

namespace pictor::mirfak::scene {

/** @brief CPU 网格 IR → GPU 上传用网格(见头注释的布局映射)。 */
[[nodiscard]] PrimitiveMesh fromMeshData(infra::asset::MeshData const& Mesh);

/** @brief 场景对象(网格 + 局部到世界变换)的导入项。 */
struct ImportedMeshItem {
    infra::Transform LocalToWorld;
    PrimitiveMesh Mesh;
};

/** @brief 场景 IR → 网格集合(注册 MeshRegistry 后按序生成 MeshComponent)。 */
struct ImportedMeshSet {
    std::vector<ImportedMeshItem> Items;
};

[[nodiscard]] ImportedMeshSet fromSceneData(infra::asset::SceneData const& Scene);

} // namespace pictor::mirfak::scene
