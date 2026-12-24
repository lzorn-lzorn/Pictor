// ============================================================================
// MtlData.cpp — CPU 材质库中间表示的二进制序列化
// ============================================================================
//
// 格式见 MtlData.hpp 头注释。实现要点与 MeshData 一致:
//   * 全部多字节字段显式小端读写(无结构体 memcpy);
//   * deserialize 对材质数、各字符串长度与总长度做精确校验, 任何不一致
//     显式拒绝;
//   * 非有限浮点(inf/NaN)在反序列化时拒绝 —— 中间表示不承载未定义数值。

#include <infra/asset/material/MtlData.hpp>

#include <cmath>
#include <cstring>
#include <functional>

namespace infra::asset {

namespace {

inline constexpr uint32_t MtlMagic = 0x31544D50u;    // 'PMT1'
inline constexpr uint16_t MtlVersion = 1;
inline constexpr uint32_t MaxMaterials = 65536;
inline constexpr uint16_t MaxNameBytes = 4095;
inline constexpr uint16_t MaxPathBytes = 1023;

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

/** @brief 校验字符串可序列化(字节上限; UTF-8 合法性由生产侧保证)。 */
[[nodiscard]] bool stringFits(std::string_view Text, uint16_t MaxBytes) noexcept
{
    return Text.size() <= MaxBytes;
}

/** @brief 校验一条材质全部数值有限。 */
[[nodiscard]] bool materialIsFinite(MtlMaterial const& Material) noexcept
{
    for (float Value : Material.Ka) {
        if (!std::isfinite(Value)) return false;
    }
    for (float Value : Material.Kd) {
        if (!std::isfinite(Value)) return false;
    }
    for (float Value : Material.Ks) {
        if (!std::isfinite(Value)) return false;
    }
    for (float Value : Material.Ke) {
        if (!std::isfinite(Value)) return false;
    }
    return std::isfinite(Material.Ns) && std::isfinite(Material.Ni)
        && std::isfinite(Material.d) && std::isfinite(Material.Tr);
}

} // namespace

MtlMaterial const* MtlData::find(std::string_view Name) const noexcept
{
    for (MtlMaterial const& Material : Materials) {
        if (Material.Name == Name) {
            return &Material;
        }
    }
    return nullptr;
}

std::expected<std::vector<std::byte>, std::string> MtlData::serialize() const
{
    if (Materials.size() > MaxMaterials) {
        return std::unexpected("mtl serialize: material count exceeds hard limit");
    }
    if (!stringFits(Name, MaxNameBytes)) {
        return std::unexpected("mtl serialize: library name too long");
    }
    for (MtlMaterial const& Material : Materials) {
        if (!stringFits(Material.Name, MaxNameBytes)) {
            return std::unexpected("mtl serialize: material name too long");
        }
        for (std::string const* Path :
             {&Material.MapKa, &Material.MapKd, &Material.MapD,
              &Material.MapBump, &Material.MapKs, &Material.MapNs}) {
            if (!stringFits(*Path, MaxPathBytes)) {
                return std::unexpected("mtl serialize: texture path too long");
            }
        }
        if (!materialIsFinite(Material)) {
            return std::unexpected("mtl serialize: material contains non-finite value");
        }
    }

    // 固定段: 头 12B + 库名长度(u32)+ 库名字节 + 材质数 u32。
    size_t const HeaderSize = 12;
    size_t const CountSize = 4;
    size_t const FixedPerMaterial = 2 + 12 * 4 + 4 * 4 + 4;   // 名称长 + 数值 + Illum
    size_t Total = HeaderSize + CountSize + Name.size() + CountSize;   // 库名 + 材质数
    for (MtlMaterial const& Material : Materials) {
        Total += FixedPerMaterial + Material.Name.size();
        for (std::string const* Path :
             {&Material.MapKa, &Material.MapKd, &Material.MapD,
              &Material.MapBump, &Material.MapKs, &Material.MapNs}) {
            Total += 2 + Path->size();
        }
    }

    std::vector<std::byte> Out(Total, std::byte{0});
    writeU32LE(Out.data(), MtlMagic);
    writeU16LE(Out.data() + 4, MtlVersion);
    writeU16LE(Out.data() + 6, 0);
    size_t Cursor = HeaderSize;
    writeU32LE(Out.data() + Cursor, static_cast<uint32_t>(Name.size()));
    Cursor += CountSize;
    std::memcpy(Out.data() + Cursor, Name.data(), Name.size());
    Cursor += Name.size();

    auto WriteString = [&](std::string const& Text) {
        writeU16LE(Out.data() + Cursor, static_cast<uint16_t>(Text.size()));
        Cursor += 2;
        if (!Text.empty()) {
            std::memcpy(Out.data() + Cursor, Text.data(), Text.size());
            Cursor += Text.size();
        }
    };

    writeU32LE(Out.data() + Cursor, static_cast<uint32_t>(Materials.size()));
    Cursor += 4;
    for (MtlMaterial const& Material : Materials) {
        WriteString(Material.Name);
        for (std::array<float, 3> const& Color :
             {Material.Ka, Material.Kd, Material.Ks, Material.Ke}) {
            for (float Value : Color) {
                writeF32LE(Out.data() + Cursor, Value);
                Cursor += 4;
            }
        }
        for (float Value : {Material.Ns, Material.Ni, Material.d, Material.Tr}) {
            writeF32LE(Out.data() + Cursor, Value);
            Cursor += 4;
        }
        writeU32LE(Out.data() + Cursor, Material.Illum);
        Cursor += 4;
        for (std::string const& Path :
             {Material.MapKa, Material.MapKd, Material.MapD,
              Material.MapBump, Material.MapKs, Material.MapNs}) {
            WriteString(Path);
        }
    }
    return Out;
}

std::expected<MtlData, std::string>
MtlData::deserialize(std::span<std::byte const> Bytes) noexcept
{
    size_t const HeaderSize = 12;
    size_t const CountSize = 4;
    if (Bytes.size() < HeaderSize + CountSize) {
        return std::unexpected("mtl deserialize: blob too small");
    }
    if (readU32LE(Bytes, 0) != MtlMagic) {
        return std::unexpected("mtl deserialize: bad magic");
    }
    if (readU16LE(Bytes, 4) != MtlVersion) {
        return std::unexpected("mtl deserialize: unsupported version");
    }
    if (readU16LE(Bytes, 6) != 0) {
        return std::unexpected("mtl deserialize: unsupported flags");
    }

    size_t Cursor = HeaderSize;
    uint32_t const NameLen = readU32LE(Bytes, Cursor);
    Cursor += CountSize;
    if (NameLen > MaxNameBytes || Cursor + NameLen > Bytes.size()) {
        return std::unexpected("mtl deserialize: library name out of range");
    }

    auto ReadString = [&](uint16_t MaxBytes, std::string& Out) -> bool {
        if (Cursor + 2 > Bytes.size()) {
            return false;
        }
        uint16_t const Len = readU16LE(Bytes, Cursor);
        Cursor += 2;
        if (Len > MaxBytes || Cursor + Len > Bytes.size()) {
            return false;
        }
        Out.assign(reinterpret_cast<char const*>(Bytes.data() + Cursor), Len);
        Cursor += Len;
        return true;
    };

    MtlData Result;
    Result.Name.assign(reinterpret_cast<char const*>(Bytes.data() + Cursor), NameLen);
    Cursor += NameLen;
    if (Cursor + 4 > Bytes.size()) {
        return std::unexpected("mtl deserialize: material count missing");
    }
    uint32_t const MaterialCount = readU32LE(Bytes, Cursor);
    Cursor += 4;
    if (MaterialCount > MaxMaterials) {
        return std::unexpected("mtl deserialize: material count exceeds hard limit");
    }

    Result.Materials.resize(MaterialCount);
    for (MtlMaterial& Material : Result.Materials) {
        if (!ReadString(MaxNameBytes, Material.Name)) {
            return std::unexpected("mtl deserialize: material name out of range");
        }
        for (std::array<float, 3>& Color : {std::ref(Material.Ka), std::ref(Material.Kd),
                                            std::ref(Material.Ks), std::ref(Material.Ke)}) {
            for (float& Value : Color) {
                if (Cursor + 4 > Bytes.size()) {
                    return std::unexpected("mtl deserialize: truncated color");
                }
                Value = readF32LE(Bytes, Cursor);
                Cursor += 4;
            }
        }
        if (Cursor + 16 > Bytes.size()) {
            return std::unexpected("mtl deserialize: truncated scalars");
        }
        Material.Ns = readF32LE(Bytes, Cursor);
        Material.Ni = readF32LE(Bytes, Cursor + 4);
        Material.d = readF32LE(Bytes, Cursor + 8);
        Material.Tr = readF32LE(Bytes, Cursor + 12);
        Cursor += 16;
        if (Cursor + 4 > Bytes.size()) {
            return std::unexpected("mtl deserialize: truncated illum");
        }
        Material.Illum = readU32LE(Bytes, Cursor);
        Cursor += 4;
        for (std::string* Path : {&Material.MapKa, &Material.MapKd, &Material.MapD,
                                  &Material.MapBump, &Material.MapKs, &Material.MapNs}) {
            if (!ReadString(MaxPathBytes, *Path)) {
                return std::unexpected("mtl deserialize: texture path out of range");
            }
        }
        if (!materialIsFinite(Material)) {
            return std::unexpected("mtl deserialize: material contains non-finite value");
        }
    }

    if (Cursor != Bytes.size()) {
        return std::unexpected("mtl deserialize: size mismatch");
    }
    return Result;
}

} // namespace infra::asset
