// ============================================================================
// SkeletonData.cpp — 骨架中间表示的二进制序列化
// ============================================================================
//
// 格式见 SkeletonData.hpp 头注释。实现要点:
//   * 全部经由 SerdeBinaryEngine 后端(字节接口), 不手写偏移;
//   * POD 数组(Parents/BindPoses)按整块 SerdeBinary 进出;
//   * deserialize 对数量一致、块大小整除、父索引合法做精确校验,
//     任何不一致显式拒绝(错误值通道, 不抛异常)。

#include <infra/asset/skeleton/SkeletonData.hpp>

#include <infra/asset/skeleton/SerdeHelpers.hpp>

#include <string>
#include <utility>

namespace infra::skeleton {

namespace {

inline constexpr uint32_t SkeletonSchemaVersion = 1;

} // namespace

bool SkeletonData::isValid() const noexcept
{
    if (BoneNames.size() != Parents.size() || BoneNames.size() != BindPoses.size()) {
        return false;
    }
    int64_t const Count = static_cast<int64_t>(BoneNames.size());
    for (int32_t Parent : Parents) {
        if (Parent < -1 || Parent >= Count) {
            return false;
        }
    }
    return true;
}

std::optional<uint32_t> SkeletonData::findBone(std::string_view BoneName) const noexcept
{
    for (size_t Index = 0; Index < BoneNames.size(); ++Index) {
        if (BoneNames[Index] == BoneName) {
            return static_cast<uint32_t>(Index);
        }
    }
    return std::nullopt;
}

std::expected<std::vector<std::byte>, std::string> SkeletonData::serialize() const
{
    if (!isValid()) {
        return std::unexpected(
            "skeleton serialize: BoneNames/Parents/BindPoses size mismatch or invalid parent");
    }

    SerdeArray BoneArray;
    BoneArray.reserve(BoneNames.size());
    for (std::string const& BoneName : BoneNames) {
        BoneArray.emplace_back(BoneName);
    }

    SerdeObject Object;
    Object.emplace_back("version", SerdeADT{uint64_t{SkeletonSchemaVersion}});
    Object.emplace_back("name", SerdeADT{Name});
    Object.emplace_back("bones", SerdeADT{std::move(BoneArray)});
    Object.emplace_back("parents",
                        SerdeADT{impl::podArrayToBinary<int32_t>(Parents)});
    Object.emplace_back("bindPoses",
                        SerdeADT{impl::podArrayToBinary<BonePose>(BindPoses)});

    return impl::serializeAdt(SerdeADT{std::move(Object)});
}

std::expected<SkeletonData, std::string>
SkeletonData::deserialize(std::span<std::byte const> Bytes)
{
    std::expected<SerdeADT, std::string> Root = impl::parseAdt(Bytes);
    if (!Root) {
        return std::unexpected("skeleton deserialize: " + Root.error());
    }

    std::expected<uint64_t, std::string> Version =
        impl::requireUintField(*Root, "version");
    if (!Version) {
        return std::unexpected(std::move(Version.error()));
    }
    if (*Version != SkeletonSchemaVersion) {
        return std::unexpected("skeleton deserialize: unsupported schema version "
                               + std::to_string(*Version));
    }

    std::expected<std::string, std::string> Name =
        impl::requireStringField(*Root, "name");
    std::expected<SerdeArray const*, std::string> Bones =
        impl::requireArrayField(*Root, "bones");
    std::expected<SerdeBinary const*, std::string> ParentsBlob =
        impl::requireBinaryField(*Root, "parents");
    std::expected<SerdeBinary const*, std::string> PosesBlob =
        impl::requireBinaryField(*Root, "bindPoses");
    if (!Name || !Bones || !ParentsBlob || !PosesBlob) {
        std::string Error = "skeleton deserialize: ";
        if (!Name) {
            Error += Name.error();
        } else if (!Bones) {
            Error += Bones.error();
        } else if (!ParentsBlob) {
            Error += ParentsBlob.error();
        } else if (!PosesBlob) {
            Error += PosesBlob.error();
        }
        return std::unexpected(std::move(Error));
    }

    SkeletonData Out;
    Out.Name = std::move(*Name);
    Out.BoneNames.reserve((*Bones)->size());
    for (SerdeADT const& BoneNode : **Bones) {
        if (!BoneNode.isString()) {
            return std::unexpected("skeleton deserialize: bone name is not a string");
        }
        Out.BoneNames.push_back(BoneNode.asString());
    }

    std::expected<std::vector<int32_t>, std::string> Parents =
        impl::podArrayFromBinary<int32_t>(**ParentsBlob, "skeleton parents");
    if (!Parents) {
        return std::unexpected(std::move(Parents.error()));
    }
    Out.Parents = std::move(*Parents);

    std::expected<std::vector<BonePose>, std::string> Poses =
        impl::podArrayFromBinary<BonePose>(**PosesBlob, "skeleton bindPoses");
    if (!Poses) {
        return std::unexpected(std::move(Poses.error()));
    }
    Out.BindPoses = std::move(*Poses);

    if (!Out.isValid()) {
        return std::unexpected(
            "skeleton deserialize: BoneNames/Parents/BindPoses size mismatch "
            "or parent index out of range");
    }
    return Out;
}

} // namespace infra::skeleton
