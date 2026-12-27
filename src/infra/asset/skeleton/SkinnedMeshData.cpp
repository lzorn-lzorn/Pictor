// ============================================================================
// SkinnedMeshData.cpp — 蒙皮网格中间表示的二进制序列化
// ============================================================================
//
// 格式见 SkinnedMeshData.hpp 头注释。实现要点:
//   * 全部 POD 数组按整块 SerdeBinary 进出(小端契约);
//   * serialize 校验顶点行数一致; deserialize 复检并拒绝非有限浮点
//     (中间表示不承载未定义几何)。

#include <infra/asset/skeleton/SkinnedMeshData.hpp>

#include <infra/asset/skeleton/SerdeHelpers.hpp>

#include <cmath>
#include <string>
#include <utility>

namespace infra::skeleton {

namespace {

inline constexpr uint32_t SkinnedMeshSchemaVersion = 1;

[[nodiscard]] bool allFinite(std::vector<float> const& Values) noexcept
{
    for (float Value : Values) {
        if (!std::isfinite(Value)) {
            return false;
        }
    }
    return true;
}

} // namespace

bool SkinnedMeshData::isValid() const noexcept
{
    if (Positions.size() % 3 != 0) {
        return false;
    }
    size_t const VertexCount = vertexCount();
    if (Normals.size() != Positions.size() || Uvs.size() != VertexCount * 2
        || BoneIndices.size() != VertexCount || BoneWeights.size() != VertexCount * 4) {
        return false;
    }
    for (uint32_t Index : Indices) {
        if (Index >= VertexCount) {
            return false;
        }
    }
    return true;
}

std::expected<std::vector<std::byte>, std::string> SkinnedMeshData::serialize() const
{
    if (!isValid()) {
        return std::unexpected(
            "skinned mesh serialize: vertex attribute row count mismatch or index out of range");
    }
    if (!allFinite(Positions) || !allFinite(Normals) || !allFinite(Uvs)
        || !allFinite(BoneWeights)) {
        return std::unexpected("skinned mesh serialize: contains non-finite value");
    }

    SerdeObject Object;
    Object.emplace_back("version", SerdeADT{uint64_t{SkinnedMeshSchemaVersion}});
    Object.emplace_back("positions", SerdeADT{impl::podArrayToBinary<float>(Positions)});
    Object.emplace_back("normals", SerdeADT{impl::podArrayToBinary<float>(Normals)});
    Object.emplace_back("uvs", SerdeADT{impl::podArrayToBinary<float>(Uvs)});
    Object.emplace_back("indices", SerdeADT{impl::podArrayToBinary<uint32_t>(Indices)});
    Object.emplace_back("boneIndices",
                        SerdeADT{impl::podArrayToBinary<uint32_t>(BoneIndices)});
    Object.emplace_back("boneWeights", SerdeADT{impl::podArrayToBinary<float>(BoneWeights)});

    return impl::serializeAdt(SerdeADT{std::move(Object)});
}

std::expected<SkinnedMeshData, std::string>
SkinnedMeshData::deserialize(std::span<std::byte const> Bytes)
{
    std::expected<SerdeADT, std::string> Root = impl::parseAdt(Bytes);
    if (!Root) {
        return std::unexpected("skinned mesh deserialize: " + Root.error());
    }

    std::expected<uint64_t, std::string> Version =
        impl::requireUintField(*Root, "version");
    if (!Version) {
        return std::unexpected(std::move(Version.error()));
    }
    if (*Version != SkinnedMeshSchemaVersion) {
        return std::unexpected("skinned mesh deserialize: unsupported schema version "
                               + std::to_string(*Version));
    }

    char const* const FieldNames[] = {
        "positions", "normals", "uvs", "indices", "boneIndices", "boneWeights",
    };
    std::expected<SerdeBinary const*, std::string> Blobs[6];
    for (size_t Index = 0; Index < 6; ++Index) {
        Blobs[Index] = impl::requireBinaryField(*Root, FieldNames[Index]);
        if (!Blobs[Index]) {
            return std::unexpected("skinned mesh deserialize: " + Blobs[Index].error());
        }
    }

    SkinnedMeshData Out;
    std::expected<std::vector<float>, std::string> Positions =
        impl::podArrayFromBinary<float>(**Blobs[0], "skinned mesh positions");
    std::expected<std::vector<float>, std::string> Normals =
        impl::podArrayFromBinary<float>(**Blobs[1], "skinned mesh normals");
    std::expected<std::vector<float>, std::string> Uvs =
        impl::podArrayFromBinary<float>(**Blobs[2], "skinned mesh uvs");
    std::expected<std::vector<uint32_t>, std::string> Indices =
        impl::podArrayFromBinary<uint32_t>(**Blobs[3], "skinned mesh indices");
    std::expected<std::vector<uint32_t>, std::string> BoneIndices =
        impl::podArrayFromBinary<uint32_t>(**Blobs[4], "skinned mesh boneIndices");
    std::expected<std::vector<float>, std::string> BoneWeights =
        impl::podArrayFromBinary<float>(**Blobs[5], "skinned mesh boneWeights");
    if (!Positions || !Normals || !Uvs || !Indices || !BoneIndices || !BoneWeights) {
        std::string Error = "skinned mesh deserialize: ";
        if (!Positions) {
            Error += Positions.error();
        } else if (!Normals) {
            Error += Normals.error();
        } else if (!Uvs) {
            Error += Uvs.error();
        } else if (!Indices) {
            Error += Indices.error();
        } else if (!BoneIndices) {
            Error += BoneIndices.error();
        } else {
            Error += BoneWeights.error();
        }
        return std::unexpected(std::move(Error));
    }
    Out.Positions = std::move(*Positions);
    Out.Normals = std::move(*Normals);
    Out.Uvs = std::move(*Uvs);
    Out.Indices = std::move(*Indices);
    Out.BoneIndices = std::move(*BoneIndices);
    Out.BoneWeights = std::move(*BoneWeights);

    if (!Out.isValid()) {
        return std::unexpected(
            "skinned mesh deserialize: vertex attribute row count mismatch "
            "or index out of range");
    }
    if (!allFinite(Out.Positions) || !allFinite(Out.Normals) || !allFinite(Out.Uvs)
        || !allFinite(Out.BoneWeights)) {
        return std::unexpected("skinned mesh deserialize: contains non-finite value");
    }
    return Out;
}

} // namespace infra::skeleton
