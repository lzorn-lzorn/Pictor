// ============================================================================
// MeshData.cpp — CPU 网格中间表示的二进制序列化
// ============================================================================
//
// 格式见 MeshData.hpp 头注释。实现要点:
//   * 全部多字节字段显式小端读写(无结构体 memcpy);
//   * deserialize 对顶点/索引数量、总长度做精确校验, 任何不一致显式拒绝;
//   * 非有限浮点(inf/NaN)在反序列化时拒绝 —— 中间表示不承载未定义几何。

#include <infra/asset/mesh/MeshData.hpp>

#include <cmath>
#include <cstring>

namespace infra::asset {

namespace {

inline constexpr uint32_t MeshMagic = 0x31534D50u;   // 'PMS1'
inline constexpr uint16_t MeshVersion = 1;
inline constexpr uint32_t MaxVertices = 16u << 20;   // 16M(与 ResourceLimits 缺省一致)
inline constexpr uint32_t MaxIndices = 64u << 20;    // 64M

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

} // namespace

void MeshData::computeBounds() noexcept
{
    Bounds = {};
    if (Vertices.empty()) {
        return;
    }
    infra::Vec3f const Min{Vertices[0].PositionX, Vertices[0].PositionY, Vertices[0].PositionZ};
    Bounds = infra::AABB(Min, Min);
    for (MeshVertex const& Vertex : Vertices) {
        Bounds = Bounds.expanded(infra::Vec3f{
            Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ});
    }
}

std::expected<std::vector<std::byte>, std::string> MeshData::serialize() const
{
    if (Vertices.size() > MaxVertices) {
        return std::unexpected("mesh serialize: vertex count exceeds hard limit");
    }
    if (Indices.size() > MaxIndices) {
        return std::unexpected("mesh serialize: index count exceeds hard limit");
    }
    if (!std::isfinite(Bounds.Min.x()) || !std::isfinite(Bounds.Min.y())
        || !std::isfinite(Bounds.Min.z()) || !std::isfinite(Bounds.Max.x())
        || !std::isfinite(Bounds.Max.y()) || !std::isfinite(Bounds.Max.z())) {
        return std::unexpected("mesh serialize: bounds must be finite");
    }
    for (MeshVertex const& Vertex : Vertices) {
        if (!std::isfinite(Vertex.PositionX) || !std::isfinite(Vertex.PositionY)
            || !std::isfinite(Vertex.PositionZ) || !std::isfinite(Vertex.NormalX)
            || !std::isfinite(Vertex.NormalY) || !std::isfinite(Vertex.NormalZ)
            || !std::isfinite(Vertex.U) || !std::isfinite(Vertex.V)) {
            return std::unexpected("mesh serialize: vertex contains non-finite value");
        }
    }

    size_t const HeaderSize = 64;
    size_t const VertexSize = 32;
    size_t const Total = HeaderSize + Vertices.size() * VertexSize + Indices.size() * 4;
    std::vector<std::byte> Out(Total, std::byte{0});

    writeU32LE(Out.data(), MeshMagic);
    writeU16LE(Out.data() + 4, MeshVersion);
    writeU16LE(Out.data() + 6, 0);
    writeU32LE(Out.data() + 8, static_cast<uint32_t>(Vertices.size()));
    writeU32LE(Out.data() + 12, static_cast<uint32_t>(Indices.size()));
    for (size_t Axis = 0; Axis < 3; ++Axis) {
        writeF32LE(Out.data() + 16 + Axis * 4, Bounds.Min[Axis]);
        writeF32LE(Out.data() + 28 + Axis * 4, Bounds.Max[Axis]);
    }

    size_t Cursor = HeaderSize;
    for (MeshVertex const& Vertex : Vertices) {
        std::byte* Target = Out.data() + Cursor;
        writeF32LE(Target, Vertex.PositionX);
        writeF32LE(Target + 4, Vertex.PositionY);
        writeF32LE(Target + 8, Vertex.PositionZ);
        writeF32LE(Target + 12, Vertex.NormalX);
        writeF32LE(Target + 16, Vertex.NormalY);
        writeF32LE(Target + 20, Vertex.NormalZ);
        writeF32LE(Target + 24, Vertex.U);
        writeF32LE(Target + 28, Vertex.V);
        Cursor += VertexSize;
    }
    for (uint32_t const Index : Indices) {
        writeU32LE(Out.data() + Cursor, Index);
        Cursor += 4;
    }
    return Out;
}

std::expected<MeshData, std::string>
MeshData::deserialize(std::span<std::byte const> Bytes) noexcept
{
    size_t const HeaderSize = 64;
    size_t const VertexSize = 32;
    if (Bytes.size() < HeaderSize) {
        return std::unexpected("mesh deserialize: blob too small");
    }
    if (readU32LE(Bytes, 0) != MeshMagic) {
        return std::unexpected("mesh deserialize: bad magic");
    }
    if (readU16LE(Bytes, 4) != MeshVersion) {
        return std::unexpected("mesh deserialize: unsupported version");
    }
    if (readU16LE(Bytes, 6) != 0) {
        return std::unexpected("mesh deserialize: unsupported flags");
    }
    uint32_t const VertexCount = readU32LE(Bytes, 8);
    uint32_t const IndexCount = readU32LE(Bytes, 12);
    if (VertexCount > MaxVertices || IndexCount > MaxIndices) {
        return std::unexpected("mesh deserialize: count exceeds hard limit");
    }
    // 总长精确校验: 任何截断/追加都显式拒绝(不宽容)。
    size_t const Expected =
        HeaderSize + static_cast<size_t>(VertexCount) * VertexSize
        + static_cast<size_t>(IndexCount) * 4;
    if (Bytes.size() != Expected) {
        return std::unexpected("mesh deserialize: size mismatch");
    }

    MeshData Out;
    Out.Vertices.resize(VertexCount);
    Out.Indices.resize(IndexCount);
    for (size_t Axis = 0; Axis < 3; ++Axis) {
        Out.Bounds.Min[Axis] = readF32LE(Bytes, 16 + Axis * 4);
        Out.Bounds.Max[Axis] = readF32LE(Bytes, 28 + Axis * 4);
    }
    if (!std::isfinite(Out.Bounds.Min.x()) || !std::isfinite(Out.Bounds.Min.y())
        || !std::isfinite(Out.Bounds.Min.z()) || !std::isfinite(Out.Bounds.Max.x())
        || !std::isfinite(Out.Bounds.Max.y()) || !std::isfinite(Out.Bounds.Max.z())) {
        return std::unexpected("mesh deserialize: bounds must be finite");
    }

    size_t Cursor = HeaderSize;
    for (MeshVertex& Vertex : Out.Vertices) {
        Vertex.PositionX = readF32LE(Bytes, Cursor);
        Vertex.PositionY = readF32LE(Bytes, Cursor + 4);
        Vertex.PositionZ = readF32LE(Bytes, Cursor + 8);
        Vertex.NormalX = readF32LE(Bytes, Cursor + 12);
        Vertex.NormalY = readF32LE(Bytes, Cursor + 16);
        Vertex.NormalZ = readF32LE(Bytes, Cursor + 20);
        Vertex.U = readF32LE(Bytes, Cursor + 24);
        Vertex.V = readF32LE(Bytes, Cursor + 28);
        Cursor += VertexSize;
        if (!std::isfinite(Vertex.PositionX) || !std::isfinite(Vertex.PositionY)
            || !std::isfinite(Vertex.PositionZ) || !std::isfinite(Vertex.NormalX)
            || !std::isfinite(Vertex.NormalY) || !std::isfinite(Vertex.NormalZ)
            || !std::isfinite(Vertex.U) || !std::isfinite(Vertex.V)) {
            return std::unexpected("mesh deserialize: vertex contains non-finite value");
        }
    }
    for (uint32_t& Index : Out.Indices) {
        Index = readU32LE(Bytes, Cursor);
        Cursor += 4;
        if (Index >= VertexCount) {
            return std::unexpected("mesh deserialize: index out of range");
        }
    }
    return Out;
}

} // namespace infra::asset
