// ============================================================================
// CookedMeshData.cpp — 烹饪网格的转换与二进制序列化
// ============================================================================
//
// 实现要点:
//   * 顶点块为 44B 固定布局(11×f32), 逐字段小端读写(不依赖内存表示);
//   * deserialize 对块长整除性/数量上限/索引范围/有限值做全量校验;
//   * 转换函数只搬运字段, 不做任何几何运算(切线双向置零/丢弃)。

#include <infra/asset/cookmesh/CookedMeshData.hpp>

#include <infra/serde/SerdeEngineFactory.hpp>

#include <cmath>
#include <cstring>
#include <string_view>
#include <utility>

namespace infra::cookmesh {

namespace {

inline constexpr uint32_t MaxVertices = 16u << 20; // 16M
inline constexpr uint32_t MaxIndices = 64u << 20;  // 64M
inline constexpr size_t CookedVertexFloatCount = 11;

[[nodiscard]] uint32_t readU32LE(std::span<std::byte const> S, size_t Off) noexcept
{
    return std::to_integer<uint32_t>(S[Off])
         | (std::to_integer<uint32_t>(S[Off + 1]) << 8)
         | (std::to_integer<uint32_t>(S[Off + 2]) << 16)
         | (std::to_integer<uint32_t>(S[Off + 3]) << 24);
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
    float Value = 0.0f;
    std::memcpy(&Value, &Bits, sizeof(Value));
    return Value;
}

/** @brief 顶点按 11×f32 小端写出。 */
void writeVertexLE(std::byte* Target, CookedVertex const& Vertex) noexcept
{
    float const Components[CookedVertexFloatCount]{
        Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ,
        Vertex.NormalX, Vertex.NormalY, Vertex.NormalZ,
        Vertex.TangentX, Vertex.TangentY, Vertex.TangentZ,
        Vertex.U, Vertex.V};
    for (size_t Index = 0; Index < CookedVertexFloatCount; ++Index) {
        writeF32LE(Target + Index * 4, Components[Index]);
    }
}

[[nodiscard]] CookedVertex readVertexLE(std::span<std::byte const> S, size_t Off) noexcept
{
    float const Components[CookedVertexFloatCount]{
        readF32LE(S, Off + 0), readF32LE(S, Off + 4), readF32LE(S, Off + 8),
        readF32LE(S, Off + 12), readF32LE(S, Off + 16), readF32LE(S, Off + 20),
        readF32LE(S, Off + 24), readF32LE(S, Off + 28), readF32LE(S, Off + 32),
        readF32LE(S, Off + 36), readF32LE(S, Off + 40)};
    return CookedVertex{
        Components[0], Components[1], Components[2],
        Components[3], Components[4], Components[5],
        Components[6], Components[7], Components[8],
        Components[9], Components[10]};
}

[[nodiscard]] bool isVertexFinite(CookedVertex const& Vertex) noexcept
{
    float const Components[CookedVertexFloatCount]{
        Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ,
        Vertex.NormalX, Vertex.NormalY, Vertex.NormalZ,
        Vertex.TangentX, Vertex.TangentY, Vertex.TangentZ,
        Vertex.U, Vertex.V};
    for (float const Component : Components) {
        if (!std::isfinite(Component)) {
            return false;
        }
    }
    return true;
}

} // namespace

// ========================= 转换 =========================

infra::AABB CookedMeshData::computeBounds() const noexcept
{
    if (Vertices.empty()) {
        return infra::AABB{};
    }
    infra::Vec3f const First{
        Vertices[0].PositionX, Vertices[0].PositionY, Vertices[0].PositionZ};
    infra::AABB Result{First, First};
    for (CookedVertex const& Vertex : Vertices) {
        Result = Result.expanded(
            infra::Vec3f{Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ});
    }
    return Result;
}

CookedMeshData CookedMeshData::fromMeshData(infra::asset::MeshData const& Mesh)
{
    CookedMeshData Result;
    Result.Vertices.reserve(Mesh.Vertices.size());
    for (infra::asset::MeshVertex const& Vertex : Mesh.Vertices) {
        Result.Vertices.push_back(CookedVertex{
            Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ,
            Vertex.NormalX, Vertex.NormalY, Vertex.NormalZ,
            0.0f, 0.0f, 0.0f,
            Vertex.U, Vertex.V});
    }
    Result.Indices = Mesh.Indices;
    return Result;
}

infra::asset::MeshData CookedMeshData::toMeshData() const
{
    infra::asset::MeshData Result;
    Result.Vertices.reserve(Vertices.size());
    for (CookedVertex const& Vertex : Vertices) {
        Result.Vertices.push_back(infra::asset::MeshVertex{
            Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ,
            Vertex.NormalX, Vertex.NormalY, Vertex.NormalZ,
            Vertex.U, Vertex.V});
    }
    Result.Indices = Indices;
    Result.computeBounds();
    return Result;
}

// ========================= 序列化 =========================

std::expected<std::vector<std::byte>, std::string> CookedMeshData::serialize() const
{
    if (Vertices.size() > MaxVertices) {
        return std::unexpected("cookmesh: serialize: vertex count exceeds hard limit");
    }
    if (Indices.size() > MaxIndices) {
        return std::unexpected("cookmesh: serialize: index count exceeds hard limit");
    }
    for (CookedVertex const& Vertex : Vertices) {
        if (!isVertexFinite(Vertex)) {
            return std::unexpected("cookmesh: serialize: vertex contains non-finite value");
        }
    }

    SerdeBinary VertexBytes(Vertices.size() * CookedVertexFloatCount * 4);
    for (size_t Index = 0; Index < Vertices.size(); ++Index) {
        writeVertexLE(VertexBytes.data() + Index * CookedVertexFloatCount * 4, Vertices[Index]);
    }
    SerdeBinary IndexBytes(Indices.size() * 4);
    for (size_t Index = 0; Index < Indices.size(); ++Index) {
        writeU32LE(IndexBytes.data() + Index * 4, Indices[Index]);
    }

    SerdeObject Object;
    Object.emplace_back("vertices", SerdeADT{std::move(VertexBytes)});
    Object.emplace_back("indices", SerdeADT{std::move(IndexBytes)});
    SerdeADT Adt{std::move(Object)};

    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("cookmesh: binary serde backend unavailable");
    }
    return Engine->serializeBytes(Adt);
}

std::expected<CookedMeshData, std::string>
CookedMeshData::deserialize(std::span<std::byte const> Bytes) noexcept
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("cookmesh: binary serde backend unavailable");
    }
    std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected(std::move(Parsed.error()));
    }
    auto const* ObjectPtr = Parsed->tryAs<std::unique_ptr<SerdeObject>>();
    if (ObjectPtr == nullptr || *ObjectPtr == nullptr) {
        return std::unexpected("cookmesh: deserialize: expected object");
    }
    SerdeObject const& Object = **ObjectPtr;

    SerdeBinary const* VertexBytes = nullptr;
    SerdeBinary const* IndexBytes = nullptr;
    for (auto const& [Key, Value] : Object) {
        if (Key == "vertices") {
            VertexBytes = Value.tryAs<SerdeBinary>();
            if (VertexBytes == nullptr) {
                return std::unexpected("cookmesh: deserialize: field 'vertices' must be binary");
            }
        }
        else if (Key == "indices") {
            IndexBytes = Value.tryAs<SerdeBinary>();
            if (IndexBytes == nullptr) {
                return std::unexpected("cookmesh: deserialize: field 'indices' must be binary");
            }
        }
    }
    if (VertexBytes == nullptr || IndexBytes == nullptr) {
        return std::unexpected("cookmesh: deserialize: missing field 'vertices' or 'indices'");
    }
    constexpr size_t VertexStride = CookedVertexFloatCount * 4;
    if (VertexBytes->size() % VertexStride != 0) {
        return std::unexpected("cookmesh: deserialize: vertex blob size not divisible by 44");
    }
    if (IndexBytes->size() % 4 != 0) {
        return std::unexpected("cookmesh: deserialize: index blob size not divisible by 4");
    }
    size_t const VertexCount = VertexBytes->size() / VertexStride;
    size_t const IndexCount = IndexBytes->size() / 4;
    if (VertexCount > MaxVertices || IndexCount > MaxIndices) {
        return std::unexpected("cookmesh: deserialize: count exceeds hard limit");
    }

    CookedMeshData Out;
    Out.Vertices.reserve(VertexCount);
    for (size_t Index = 0; Index < VertexCount; ++Index) {
        CookedVertex Vertex = readVertexLE(*VertexBytes, Index * VertexStride);
        if (!isVertexFinite(Vertex)) {
            return std::unexpected("cookmesh: deserialize: vertex contains non-finite value");
        }
        Out.Vertices.push_back(Vertex);
    }
    Out.Indices.reserve(IndexCount);
    for (size_t Index = 0; Index < IndexCount; ++Index) {
        uint32_t const Value = readU32LE(*IndexBytes, Index * 4);
        if (Value >= VertexCount) {
            return std::unexpected("cookmesh: deserialize: index out of range");
        }
        Out.Indices.push_back(Value);
    }
    return Out;
}

} // namespace infra::cookmesh
