// ============================================================================
// CharacterAsset.cpp — 角色聚合资产的序列化、解码器与注册入口
// ============================================================================
//
// 格式见 CharacterAsset.hpp 头注释。实现要点:
//   * 嵌套 IR 各自序列化为子块(SerdeBinary), 顶层只做信封装配;
//   * codec 与注册入口集中于此: decode = deserialize → Any, encode =
//     Any 内 CharacterAsset → serialize;
//   * registerSkeletonAssetIntegration 同时注册 glTF 翻译器(实例注入,
//     无静态初始化; 重复调用幂等)。

#include <infra/asset/skeleton/CharacterAsset.hpp>

#include <infra/asset/Asset.hpp>
#include <infra/asset/skeleton/GltfTranslator.hpp>
#include <infra/asset/skeleton/SerdeHelpers.hpp>
#include <infra/asset/translators/ITranslator.hpp>

#include <memory>
#include <string>
#include <utility>

namespace infra::skeleton {

namespace {

inline constexpr uint32_t CharacterSchemaVersion = 1;

} // namespace

std::expected<std::vector<std::byte>, std::string> CharacterAsset::serialize() const
{
    std::expected<std::vector<std::byte>, std::string> SkeletonBlob = Skeleton.serialize();
    if (!SkeletonBlob) {
        return std::unexpected("character serialize: skeleton: " + SkeletonBlob.error());
    }

    SerdeArray MeshArray;
    MeshArray.reserve(Meshes.size());
    for (SkinnedMeshData const& Mesh : Meshes) {
        std::expected<std::vector<std::byte>, std::string> MeshBlob = Mesh.serialize();
        if (!MeshBlob) {
            return std::unexpected("character serialize: mesh: " + MeshBlob.error());
        }
        MeshArray.emplace_back(SerdeBinary{std::move(*MeshBlob)});
    }

    SerdeArray ClipArray;
    ClipArray.reserve(Clips.size());
    for (AnimationClipData const& Clip : Clips) {
        std::expected<std::vector<std::byte>, std::string> ClipBlob = Clip.serialize();
        if (!ClipBlob) {
            return std::unexpected("character serialize: clip: " + ClipBlob.error());
        }
        ClipArray.emplace_back(SerdeBinary{std::move(*ClipBlob)});
    }

    SerdeObject Object;
    Object.emplace_back("version", SerdeADT{uint64_t{CharacterSchemaVersion}});
    Object.emplace_back("skeleton", SerdeADT{SerdeBinary{std::move(*SkeletonBlob)}});
    Object.emplace_back("meshes", SerdeADT{std::move(MeshArray)});
    Object.emplace_back("clips", SerdeADT{std::move(ClipArray)});

    return impl::serializeAdt(SerdeADT{std::move(Object)});
}

std::expected<CharacterAsset, std::string>
CharacterAsset::deserialize(std::span<std::byte const> Bytes)
{
    std::expected<SerdeADT, std::string> Root = impl::parseAdt(Bytes);
    if (!Root) {
        return std::unexpected("character deserialize: " + Root.error());
    }

    std::expected<uint64_t, std::string> Version = impl::requireUintField(*Root, "version");
    if (!Version) {
        return std::unexpected(std::move(Version.error()));
    }
    if (*Version != CharacterSchemaVersion) {
        return std::unexpected("character deserialize: unsupported schema version "
                               + std::to_string(*Version));
    }

    std::expected<SerdeBinary const*, std::string> SkeletonBlob =
        impl::requireBinaryField(*Root, "skeleton");
    std::expected<SerdeArray const*, std::string> Meshes =
        impl::requireArrayField(*Root, "meshes");
    std::expected<SerdeArray const*, std::string> Clips =
        impl::requireArrayField(*Root, "clips");
    if (!SkeletonBlob || !Meshes || !Clips) {
        std::string Error = "character deserialize: ";
        if (!SkeletonBlob) {
            Error += SkeletonBlob.error();
        } else if (!Meshes) {
            Error += Meshes.error();
        } else {
            Error += Clips.error();
        }
        return std::unexpected(std::move(Error));
    }

    CharacterAsset Out;
    std::expected<SkeletonData, std::string> Skeleton =
        SkeletonData::deserialize(**SkeletonBlob);
    if (!Skeleton) {
        return std::unexpected("character deserialize: skeleton: " + Skeleton.error());
    }
    Out.Skeleton = std::move(*Skeleton);

    Out.Meshes.reserve((*Meshes)->size());
    for (SerdeADT const& MeshNode : **Meshes) {
        if (!MeshNode.isBinary()) {
            return std::unexpected("character deserialize: mesh entry is not a binary block");
        }
        std::expected<SkinnedMeshData, std::string> Mesh =
            SkinnedMeshData::deserialize(MeshNode.asBinary());
        if (!Mesh) {
            return std::unexpected("character deserialize: mesh: " + Mesh.error());
        }
        Out.Meshes.push_back(std::move(*Mesh));
    }

    Out.Clips.reserve((*Clips)->size());
    for (SerdeADT const& ClipNode : **Clips) {
        if (!ClipNode.isBinary()) {
            return std::unexpected("character deserialize: clip entry is not a binary block");
        }
        std::expected<AnimationClipData, std::string> Clip =
            AnimationClipData::deserialize(ClipNode.asBinary());
        if (!Clip) {
            return std::unexpected("character deserialize: clip: " + Clip.error());
        }
        Out.Clips.push_back(std::move(*Clip));
    }
    return Out;
}

std::expected<infra::Any, std::string>
CharacterAssetCodec::decode(infra::asset::Asset const& InAsset)
{
    std::expected<CharacterAsset, std::string> Character =
        CharacterAsset::deserialize(InAsset.bytes());
    if (!Character) {
        return std::unexpected(std::move(Character.error()));
    }
    return infra::Any(std::in_place_type_t<CharacterAsset>(), std::move(*Character));
}

std::expected<std::vector<std::byte>, std::string>
CharacterAssetCodec::encode(infra::Any const& Native)
{
    CharacterAsset const* Character = Native.castPtr<CharacterAsset>();
    if (!Character) {
        return std::unexpected("character encode: native object is not a CharacterAsset");
    }
    return Character->serialize();
}

void registerSkeletonAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                                      infra::asset::AssetCodecRegistry& Codecs)
{
    // 重复调用被注册表拒绝 → 幂等(注册表按 id/类别唯一)。
    Codecs.registerCodec(infra::asset::EAssetType::Skeleton,
                         std::make_unique<CharacterAssetCodec>());
    Translators.add(std::make_unique<GltfTranslator>());
}

} // namespace infra::skeleton
