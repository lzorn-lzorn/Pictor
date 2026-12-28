#pragma once
// ============================================================================
// AssetType.hpp — 资产类别 / 生命周期状态 / 封装标志(infra/asset 模块)
// ============================================================================
//
// EAssetType 是 Asset 的"类别标签": 决定负载字节由哪个 IAssetCodec 解释。
// 内置类别取值固定(持久化兼容); CustomBase 起的值域开放给模块/用户注册,
// 引擎只认"类别 + 解码器", 不认具体业务类型, 避免中心枚举爆炸。
//
// EAssetState 是生命周期状态(状态机见 Asset.hpp)。
// EAssetFlags 是 PAS1 封装头的标志位(二进制格式见 Asset.hpp)。

#include <infra/common/Export.hpp>
#include <cstdint>
#include <string_view>

namespace infra::asset {

enum class EAssetType : uint32_t {
    Unknown = 0,   // 未指定/无法推断: 退化为纯字节容器
    Scene,         // 场景描述(负载 = PSC1 SceneData 二进制, 或场景序列化文本)
    Object,        // 场景对象模板 / prefab
    Light,         // 光源描述
    Mesh,          // 网格几何(负载 = PMS1 MeshData 二进制)
    Material,      // 材质
    Camera,        // 相机
    // 7 号曾为 Image: 2026-12-20 与 Texture 合并(两者同解码同管线, 语义重复);
    // 数值 7 永久保留不再使用(内置类别取值固定的持久化契约)。
    Texture = 8,   // 纹理(负载 = PNG/JPEG/WebP 等原始编码字节, 解码走 infra::texture;
                   // UI 精灵 vs PBR 贴图的策略差异由导入设置/管线预设承载)
    TextureContainer = 9, // 容器纹理 KTX1/KTX2/DDS(负载 = 容器字节; 解码走 infra::texture)
    UIDesc = 10,   // UI 描述(caelum widget 树; 负载 = "pictor.ui/1" JSON 文本)
    Font = 11,     // 字体(负载 = TTF/OTF/TTC/WOFF/WOFF2 原始字节, 见 font/FontFile.hpp)
    Audio = 12,    // 音频
    Shader = 13,   // 着色器
    Script = 14,   // 脚本源码(类型空间保留; 导入方案见 intermediate/asset-pipeline)
    MaterialLibrary = 15, // 材质库(.mtl; 负载 = PMT1 MtlData 二进制)
    DataTable = 16,   // 数据表(CSV/Excel 统一翻译产物; 列式存储 + 主键索引)
    Video = 17,       // 视频(容器/轨道元数据 + 平台解码旁路; 负载 = 源容器字节)
    Skeleton = 18,    // 骨骼/角色聚合(骨架 + 蒙皮网格 + 动画剪辑集)
    Animation = 19,   // 动画剪辑(量化曲线 + 事件轨道)
    CustomBase = 0x8000'0000,   // 自定义类别起点(此后值域开放)
};

/** @brief 资产生命周期状态。 */
enum class EAssetState : uint8_t {
    Empty,    // 只有元数据(Url/类型), 字节尚未注入 —— "待加载壳"
    Loading,  // 异步加载在途: 请求已发出, 字节尚未到达(句柄已可用)
    Loaded,   // 字节已注入并通过哈希校验, 尚未解码
    Ready,    // 已解码, 原生对象缓存, as<T>() 可用
    Failed,   // 加载或解码失败, error() 记录原因(可重试)
};

/** @brief PAS1 封装头标志位。 */
enum EAssetFlags : uint16_t {
    AssetFlagNone       = 0,
    AssetFlagCompressed = 1u << 0,   // 负载经 zstd 压缩(RawSize 为解压后大小)
    // 其余位保留: 复合资产(内嵌子资产)、增量补丁等后续占用;
    // unpack 拒绝任何未识别位(前向兼容的失败是显式的)。
};

/** @brief 类别名的诊断文本(日志/错误消息用; 未知取值返回 "unknown")。 */
[[nodiscard]] PICTOR_CORE_API std::string_view assetTypeName(EAssetType Type) noexcept;

} // namespace infra::asset
