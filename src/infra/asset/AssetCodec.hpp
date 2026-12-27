#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// AssetCodec.hpp — 资产解码器注册表(infra/asset 模块)
// ============================================================================
//
// [职责边界]
//   Asset 只定义"信封"(类别 + 字节 + 元数据); 字节如何变成原生对象由各模块
//   自行注册的 IAssetCodec 决定。依赖方向保持 infra → 业务:
//     infra::asset 不 include mirfak/caelum;
//     mirfak 在模块初始化时把 Scene/Mesh/Material 的 codec 注册进来。
//
// [内置 codec]
//   Font(本模块自带, 见 font/FontFile.hpp): decode = loadFontFromMemory 的
//   格式识别 + 结构校验结果。注册发生在 AssetCodecRegistry::instance()
//   的首次调用(函数局部静态, 无静态初始化顺序问题)。
//
// [模块注册的典型实现]
//   Texture: decode = infra::texture::loadFromMemory → RGBA8 结果
//            (codec 实现与注册在 infra/asset/texture 模块, 避免 InfraAsset
//             反向依赖 InfraTexture)
//   UIDesc : decode = caelum::UILoader 解析描述文本 → widget 树
//   Scene  : decode = serde(JSON/TOML, 后续二进制后端) 反序列化组件集合
//
// [线程契约]
//   registerCodec 须在解码发生前完成(模块初始化期, 单线程);
//   之后注册表只读, find 任意线程可并发调用。

#include <infra/asset/AssetType.hpp>
#include <infra/containers/Any.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace infra::asset {

class Asset;   // 前向声明: decode 只按引用使用信封, 不依赖完整定义
               // (Asset.hpp 反向包含本头以获得 fromNative/mutate 模板体)

class PICTOR_CORE_API IAssetCodec {
public:
    virtual ~IAssetCodec() = default;

    /** @brief 负载字节 → 原生对象(Any 缓存); 失败返回诊断信息。 */
    virtual std::expected<infra::Any, std::string> decode(Asset const& InAsset) = 0;

    /** @brief 原生对象 → 负载字节(供 AssetManager 保存/打包资产)。 */
    virtual std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) = 0;
};

class PICTOR_CORE_API AssetCodecRegistry {
public:
    /** @brief 单例; 首次调用时注册内置 codec(Font)。 */
    static AssetCodecRegistry& instance() noexcept;

    /** @brief 注册类别解码器(同类别重复注册返回 false)。 */
    bool registerCodec(EAssetType Type, std::unique_ptr<IAssetCodec> Codec);

    /** @brief 查询解码器(解码器内部状态可写, 故返回非 const 指针)。 */
    [[nodiscard]] IAssetCodec* find(EAssetType Type) noexcept;

    AssetCodecRegistry(AssetCodecRegistry const&) = delete;
    AssetCodecRegistry& operator=(AssetCodecRegistry const&) = delete;

private:
    AssetCodecRegistry() = default;
    std::unordered_map<EAssetType, std::unique_ptr<IAssetCodec>> Codecs_;
};

} // namespace infra::asset
