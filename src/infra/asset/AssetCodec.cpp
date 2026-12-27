// ============================================================================
// AssetCodec.cpp — 解码器注册表实现 + 内置 codec(Font/Mesh/Scene)
// ============================================================================
//
// 注册表是函数局部静态单例: 首次访问时注册内置 codec, 之后只读; 无静态
// 初始化顺序问题。内置 codec 的负载类型全部属于 infra 本身:
//   Font — 原始字体字节 → FontFile(格式识别 + 结构校验, 见 FontFile.hpp)
//   Mesh — PMS1 MeshData 二进制 ↔ MeshData(见 mesh/MeshData.hpp)
//   Scene— PSC1 SceneData 二进制 ↔ SceneData(见 scene/SceneData.hpp)
// 业务模块的 codec(Image/Texture/UIDesc…)由各模块经 registerCodec 显式注册,
// 见 infra/asset/texture/AssetBinding.hpp 与 caelum/AssetBinding.hpp。

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetCodec.hpp>

#include <infra/asset/font/FontFile.hpp>
#include <infra/asset/material/MtlData.hpp>
#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/scene/SceneData.hpp>

#include <utility>

namespace infra::asset {

namespace {

/**
 * @brief 内置 Font 解码器: 负载必须是结构完整的字体容器(见 FontFile.hpp)。
 */
class FontAssetCodec final : public IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(Asset const& InAsset) override
    {
        auto Font = loadFontFromMemory(std::span<uint8_t const>(
            reinterpret_cast<uint8_t const*>(InAsset.bytes().data()), InAsset.bytes().size()));
        if (!Font) {
            return std::unexpected(std::move(Font.error()));
        }
        return infra::Any(std::in_place_type_t<FontFile>(), std::move(*Font));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override
    {
        FontFile const* Font = Native.castPtr<FontFile>();
        if (!Font) {
            return std::unexpected("font encode: native object is not a FontFile");
        }
        std::vector<std::byte> Out;
        Out.reserve(Font->Bytes.size());
        for (uint8_t B : Font->Bytes) {
            Out.push_back(static_cast<std::byte>(B));
        }
        return Out;
    }
};

/** @brief 内置 Mesh 解码器: 负载 = PMS1 二进制 → MeshData。 */
class MeshAssetCodec final : public IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(Asset const& InAsset) override
    {
        auto Mesh = MeshData::deserialize(InAsset.bytes());
        if (!Mesh) {
            return std::unexpected(std::move(Mesh.error()));
        }
        return infra::Any(std::in_place_type_t<MeshData>(), std::move(*Mesh));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override
    {
        MeshData const* Mesh = Native.castPtr<MeshData>();
        if (!Mesh) {
            return std::unexpected("mesh encode: native object is not a MeshData");
        }
        return Mesh->serialize();
    }
};

/** @brief 内置 Scene 解码器: 负载 = PSC1 二进制 → SceneData。 */
class SceneAssetCodec final : public IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(Asset const& InAsset) override
    {
        auto Scene = SceneData::deserialize(InAsset.bytes());
        if (!Scene) {
            return std::unexpected(std::move(Scene.error()));
        }
        return infra::Any(std::in_place_type_t<SceneData>(), std::move(*Scene));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override
    {
        SceneData const* Scene = Native.castPtr<SceneData>();
        if (!Scene) {
            return std::unexpected("scene encode: native object is not a SceneData");
        }
        return Scene->serialize();
    }
};

/** @brief 内置材质库解码器: 负载 = PMT1 二进制 → MtlData。 */
class MtlAssetCodec final : public IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(Asset const& InAsset) override
    {
        auto Mtl = MtlData::deserialize(InAsset.bytes());
        if (!Mtl) {
            return std::unexpected(std::move(Mtl.error()));
        }
        return infra::Any(std::in_place_type_t<MtlData>(), std::move(*Mtl));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override
    {
        MtlData const* Mtl = Native.castPtr<MtlData>();
        if (!Mtl) {
            return std::unexpected("mtl encode: native object is not a MtlData");
        }
        return Mtl->serialize();
    }
};

} // namespace

AssetCodecRegistry& AssetCodecRegistry::instance() noexcept
{
    static AssetCodecRegistry Registry;   // 私有默认构造: 成员函数可访问
    static bool const BuiltinRegistered = [&] {
        Registry.registerCodec(EAssetType::Font, std::make_unique<FontAssetCodec>());
        Registry.registerCodec(EAssetType::Mesh, std::make_unique<MeshAssetCodec>());
        Registry.registerCodec(EAssetType::Scene, std::make_unique<SceneAssetCodec>());
        Registry.registerCodec(EAssetType::MaterialLibrary, std::make_unique<MtlAssetCodec>());
        return true;
    }();
    (void)BuiltinRegistered;
    return Registry;
}

bool AssetCodecRegistry::registerCodec(EAssetType Type, std::unique_ptr<IAssetCodec> Codec)
{
    if (!Codec || Codecs_.contains(Type)) {
        return false;
    }
    Codecs_.emplace(Type, std::move(Codec));
    return true;
}

IAssetCodec* AssetCodecRegistry::find(EAssetType Type) noexcept
{
    auto const It = Codecs_.find(Type);
    return It == Codecs_.end() ? nullptr : It->second.get();
}

} // namespace infra::asset
