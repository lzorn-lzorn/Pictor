#pragma once
// ============================================================================
// DependencyRole.hpp — 资产依赖边的类型化角色(infra/asset 模块)
// ============================================================================
//
// [定位]
//   依赖不再是"Url 列表", 而是带角色的类型化边: 消费方按角色理解依赖
//   语义(材质槽/贴图绑定/图集区域/LOD 层级/外键引用…), 资产图据此做
//   失效传播与打包聚合。角色值随 .asset 依赖表持久化, 新增角色只追加
//   取值, 不改变既有数值(格式版本独立演进, 旧值无兼容义务)。
//
// [取值约定]
//   GenericBase 起为模块自定义角色开放值域(高 8 位做模块空间区分,
//   低 8 位模块内取值; 未冲突模块可随意使用)。

#include <infra/common/Url.hpp>

#include <cstdint>
#include <string_view>

namespace infra::asset {

enum class EAssetDependencyRole : uint16_t {
    Generic = 0,       // 通用引用(无特定语义)
    MaterialSlot,      // 网格 → 材质(子网格/材质槽)
    TextureBinding,    // 材质/描述 → 纹理(绑定名由依赖 Url 承载)
    AtlasRegion,       // 纹理/网格 → 图集描述(区域表)
    LodLevel,          // LOD 聚合 → 网格(层级序号入依赖元数据)
    CollisionMesh,     // 网格 → 碰撞网格
    SkeletonRef,       // 蒙皮网格/动画 → 骨架
    AnimationClip,     // 角色聚合 → 动画剪辑
    ForeignRef,        // 数据表 → 被引用数据表(外键)
    GenericBase = 0x0100,   // 模块自定义角色起点(此后值域开放)
};

/** @brief 角色诊断文本(未知取值返回 "unknown")。 */
[[nodiscard]] constexpr std::string_view assetDependencyRoleName(EAssetDependencyRole Role) noexcept
{
    using namespace std::string_view_literals;
    switch (Role) {
    case EAssetDependencyRole::Generic:        return "generic"sv;
    case EAssetDependencyRole::MaterialSlot:   return "materialSlot"sv;
    case EAssetDependencyRole::TextureBinding: return "textureBinding"sv;
    case EAssetDependencyRole::AtlasRegion:    return "atlasRegion"sv;
    case EAssetDependencyRole::LodLevel:       return "lodLevel"sv;
    case EAssetDependencyRole::CollisionMesh:  return "collisionMesh"sv;
    case EAssetDependencyRole::SkeletonRef:    return "skeletonRef"sv;
    case EAssetDependencyRole::AnimationClip:  return "animationClip"sv;
    case EAssetDependencyRole::ForeignRef:     return "foreignRef"sv;
    default:                                   return "unknown"sv;
    }
}

/** @brief 一条类型化依赖边(Url 定位 + 角色语义 + 内容指纹)。 */
struct AssetDependency {
    EAssetDependencyRole Role{EAssetDependencyRole::Generic};
    infra::Url UrlValue;
    uint64_t ContentHash{0};   // 依赖目标内容指纹(打包/失效用; 0 = 未记录)
};

} // namespace infra::asset
