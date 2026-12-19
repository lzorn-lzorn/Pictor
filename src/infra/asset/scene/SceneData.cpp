// ============================================================================
// SceneData.cpp — CPU 场景中间表示的二进制序列化
// ============================================================================
//
// 格式见 SceneData.hpp 头注释。嵌套网格块复用 MeshData 的 PMS1 序列化
// (自身带魔数/长度/校验), 场景层只做容器与界内校验 —— 单一职责, 也保证
// 网格块可独立抽用(如缓存平台无关段)。

#include <infra/asset/scene/SceneData.hpp>

#include <cstring>

namespace infra::asset {

namespace {

inline constexpr uint32_t SceneMagic = 0x31435350u;   // 'PSC1'
inline constexpr uint16_t SceneVersion = 1;
inline constexpr uint32_t MaxObjects = 65536;
inline constexpr size_t MaxObjectNameBytes = 4095;
inline constexpr size_t SceneHeaderSize = 16;

[[nodiscard]] uint16_t readU16LE(std::span<std::byte const> S, size_t Off) noexcept
{
    return static_cast<uint16_t>(std::to_integer<uint16_t>(S[Off])
           | (std::to_integer<uint16_t>(S[Off + 1]) << 8));
}

[[nodiscard]] uint32_t readU32LE(std::span<std::byte const> S, size_t Off) noexcept
{
    return std::to_integer<uint32_t>(S[Off])
         | (std::to_integer<uint32_t>(S[Off + 1]) << 8)
         | (std::to_integer<uint32_t>(S[Off + 2]) << 16)
         | (std::to_integer<uint32_t>(S[Off + 3]) << 24);
}

[[nodiscard]] uint64_t readU64LE(std::span<std::byte const> S, size_t Off) noexcept
{
    return static_cast<uint64_t>(readU32LE(S, Off))
         | (static_cast<uint64_t>(readU32LE(S, Off + 4)) << 32);
}

void writeU16LE(std::byte* D, uint16_t V) noexcept
{
    D[0] = static_cast<std::byte>(V & 0xFFu);
    D[1] = static_cast<std::byte>(V >> 8);
}

void writeU32LE(std::byte* D, uint32_t V) noexcept
{
    D[0] = static_cast<std::byte>(V & 0xFFu);
    D[1] = static_cast<std::byte>((V >> 8) & 0xFFu);
    D[2] = static_cast<std::byte>((V >> 16) & 0xFFu);
    D[3] = static_cast<std::byte>(V >> 24);
}

void writeU64LE(std::byte* D, uint64_t V) noexcept
{
    writeU32LE(D, static_cast<uint32_t>(V & 0xFFFF'FFFFu));
    writeU32LE(D + 4, static_cast<uint32_t>(V >> 32));
}

void writeF32LE(std::byte* D, float V) noexcept
{
    uint32_t Bits = 0;
    std::memcpy(&Bits, &V, sizeof(Bits));
    writeU32LE(D, Bits);
}

[[nodiscard]] float readF32LE(std::span<std::byte const> S, size_t Off) noexcept
{
    uint32_t const Bits = readU32LE(S, Off);
    float Value = 0;
    std::memcpy(&Value, &Bits, sizeof(Value));
    return Value;
}

void appendBytes(std::vector<std::byte>& Out, std::span<std::byte const> Bytes)
{
    Out.insert(Out.end(), Bytes.begin(), Bytes.end());
}

} // namespace

std::expected<std::vector<std::byte>, std::string> SceneData::serialize() const
{
    if (Objects.size() > MaxObjects) {
        return std::unexpected("scene serialize: object count exceeds hard limit");
    }
    if (Name.size() > 0xFFFFu) {
        return std::unexpected("scene serialize: scene name too long");
    }

    std::vector<std::byte> Out;
    Out.reserve(SceneHeaderSize + Name.size() + Objects.size() * 64);

    // 头 16B: 先扩容后逐字段回填
    Out.resize(SceneHeaderSize, std::byte{0});
    writeU32LE(Out.data(), SceneMagic);
    writeU16LE(Out.data() + 4, SceneVersion);
    writeU16LE(Out.data() + 6, 0);
    writeU32LE(Out.data() + 8, static_cast<uint32_t>(Objects.size()));
    writeU32LE(Out.data() + 12, static_cast<uint32_t>(Name.size()));

    appendBytes(Out, std::span<std::byte const>(
        reinterpret_cast<std::byte const*>(Name.data()), Name.size()));

    for (SceneObject const& Object : Objects) {
        if (Object.Name.size() > MaxObjectNameBytes) {
            return std::unexpected("scene serialize: object name too long");
        }
        Out.resize(Out.size() + 2);
        writeU16LE(Out.data() + Out.size() - 2,
                   static_cast<uint16_t>(Object.Name.size()));
        appendBytes(Out, std::span<std::byte const>(
            reinterpret_cast<std::byte const*>(Object.Name.data()), Object.Name.size()));

        auto MeshBlob = Object.Mesh.serialize();
        if (!MeshBlob) {
            return std::unexpected(std::move(MeshBlob.error()));
        }

        size_t const TransformOffset = Out.size();
        Out.resize(Out.size() + 40);
        std::byte* TransformBase = Out.data() + TransformOffset;
        writeF32LE(TransformBase, Object.LocalToWorld.Position.x());
        writeF32LE(TransformBase + 4, Object.LocalToWorld.Position.y());
        writeF32LE(TransformBase + 8, Object.LocalToWorld.Position.z());
        writeF32LE(TransformBase + 12, Object.LocalToWorld.Rotation.x());
        writeF32LE(TransformBase + 16, Object.LocalToWorld.Rotation.y());
        writeF32LE(TransformBase + 20, Object.LocalToWorld.Rotation.z());
        writeF32LE(TransformBase + 24, Object.LocalToWorld.Rotation.w());
        writeF32LE(TransformBase + 28, Object.LocalToWorld.Scale.x());
        writeF32LE(TransformBase + 32, Object.LocalToWorld.Scale.y());
        writeF32LE(TransformBase + 36, Object.LocalToWorld.Scale.z());

        Out.resize(Out.size() + 8);
        writeU64LE(Out.data() + Out.size() - 8,
                   static_cast<uint64_t>(MeshBlob->size()));
        appendBytes(Out, *MeshBlob);
    }
    return Out;
}

std::expected<SceneData, std::string>
SceneData::deserialize(std::span<std::byte const> Bytes) noexcept
{
    if (Bytes.size() < SceneHeaderSize) {
        return std::unexpected("scene deserialize: blob too small");
    }
    if (readU32LE(Bytes, 0) != SceneMagic) {
        return std::unexpected("scene deserialize: bad magic");
    }
    if (readU16LE(Bytes, 4) != SceneVersion) {
        return std::unexpected("scene deserialize: unsupported version");
    }
    if (readU16LE(Bytes, 6) != 0) {
        return std::unexpected("scene deserialize: unsupported flags");
    }
    uint32_t const ObjectCount = readU32LE(Bytes, 8);
    uint32_t const NameLen = readU32LE(Bytes, 12);
    if (ObjectCount > MaxObjects) {
        return std::unexpected("scene deserialize: object count exceeds hard limit");
    }
    if (NameLen > 0xFFFFu || SceneHeaderSize + NameLen > Bytes.size()) {
        return std::unexpected("scene deserialize: name out of bounds");
    }

    SceneData Out;
    Out.Name.assign(reinterpret_cast<char const*>(Bytes.data() + SceneHeaderSize), NameLen);

    size_t Cursor = SceneHeaderSize + NameLen;
    Out.Objects.reserve(ObjectCount);
    for (uint32_t ObjectIndex = 0; ObjectIndex < ObjectCount; ++ObjectIndex) {
        if (Cursor + 2 > Bytes.size()) {
            return std::unexpected("scene deserialize: truncated object name");
        }
        uint16_t const ObjectNameLen = readU16LE(Bytes, Cursor);
        Cursor += 2;
        if (Cursor + ObjectNameLen + 40 + 8 > Bytes.size()) {
            return std::unexpected("scene deserialize: truncated object record");
        }

        SceneObject Object;
        Object.Name.assign(reinterpret_cast<char const*>(Bytes.data() + Cursor),
                           ObjectNameLen);
        Cursor += ObjectNameLen;

        auto ReadVec3 = [&](size_t Off) {
            return infra::Vec3f(readF32LE(Bytes, Cursor + Off),
                                readF32LE(Bytes, Cursor + Off + 4),
                                readF32LE(Bytes, Cursor + Off + 8));
        };
        Object.LocalToWorld.Position = ReadVec3(0);
        Object.LocalToWorld.Rotation = infra::Quaternion(
            readF32LE(Bytes, Cursor + 12), readF32LE(Bytes, Cursor + 16),
            readF32LE(Bytes, Cursor + 20), readF32LE(Bytes, Cursor + 24));
        Object.LocalToWorld.Scale = ReadVec3(28);
        Cursor += 40;

        uint64_t const MeshBytes = readU64LE(Bytes, Cursor);
        Cursor += 8;
        if (MeshBytes > Bytes.size() - Cursor) {
            return std::unexpected("scene deserialize: mesh block out of bounds");
        }
        auto Mesh = MeshData::deserialize(Bytes.subspan(Cursor, static_cast<size_t>(MeshBytes)));
        if (!Mesh) {
            return std::unexpected(std::move(Mesh.error()));
        }
        Object.Mesh = std::move(*Mesh);
        Cursor += static_cast<size_t>(MeshBytes);
        Out.Objects.push_back(std::move(Object));
    }
    if (Cursor != Bytes.size()) {
        return std::unexpected("scene deserialize: size mismatch");
    }
    return Out;
}

} // namespace infra::asset
