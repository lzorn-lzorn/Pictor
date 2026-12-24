// ============================================================================
// Asset.cpp — 全引擎统一资产容器实现
// ============================================================================
//
// 二进制格式与状态机语义见 Asset.hpp 头注释。实现要点:
//   * 头部定长 64B, 全部多字节字段显式小端读写(无结构体 memcpy, 规避
//     对齐/端序坑); HeaderCrc 用标准 crc32(多项式 0xEDB88320);
//   * 依赖表逐条界内校验后才接受任何偏移, 恶意/腐坏输入不会越界读;
//   * unpack 对未知 flag 位显式拒绝(前向兼容的失败必须可见);
//   * v1 不实现压缩: 负载原样存储, Compressed 位被 unpack 拒绝。

#include <infra/asset/Asset.hpp>

#include <infra/asset/AssetCodec.hpp>
#include <infra/math/Hash.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace infra::asset {

namespace {

inline constexpr uint32_t AssetMagic = 0x31534150u;   // 'PAS1'
inline constexpr uint16_t AssetVersion = 1;
inline constexpr size_t HeaderSize = 64;

// ---- 小端读写(显式逐字节) ----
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

// ---- crc32(标准 IEEE 802.3, 反射式, 多项式 0xEDB88320) ----
[[nodiscard]] uint32_t crc32(std::span<std::byte const> Data) noexcept
{
    static const std::array<uint32_t, 256> Table = [] {
        std::array<uint32_t, 256> T{};
        for (uint32_t I = 0; I < 256; ++I) {
            uint32_t C = I;
            for (int J = 0; J < 8; ++J) {
                C = (C & 1u) ? (0xEDB88320u ^ (C >> 1)) : (C >> 1);
            }
            T[I] = C;
        }
        return T;
    }();
    uint32_t C = 0xFFFF'FFFFu;
    for (std::byte const B : Data) {
        C = Table[(C ^ std::to_integer<uint32_t>(B)) & 0xFFu] ^ (C >> 8);
    }
    return C ^ 0xFFFF'FFFFu;
}

/** @brief 负载哈希: FNV-1a64(与 Url 哈希同源, 见 infra/math/Hash.hpp)。 */
[[nodiscard]] uint64_t computePayloadHash(std::span<std::byte const> Bytes) noexcept
{
    return infra::hash::fnv1a64(
        reinterpret_cast<uint8_t const*>(Bytes.data()), Bytes.size());
}

/** @brief 扩展名 ASCII 小写折叠(仅 A-Z)。 */
[[nodiscard]] std::string lowerAscii(std::string_view Text)
{
    std::string Out(Text);
    for (char& C : Out) {
        if (C >= 'A' && C <= 'Z') {
            C = static_cast<char>(C - 'A' + 'a');
        }
    }
    return Out;
}

} // namespace

// ============================ 类别诊断 ======================================

std::string_view assetTypeName(EAssetType Type) noexcept
{
    using namespace std::string_view_literals;
    switch (Type) {
    case EAssetType::Unknown:  return "unknown"sv;
    case EAssetType::Scene:    return "scene"sv;
    case EAssetType::Object:   return "object"sv;
    case EAssetType::Light:    return "light"sv;
    case EAssetType::Mesh:     return "mesh"sv;
    case EAssetType::Material: return "material"sv;
    case EAssetType::Camera:   return "camera"sv;
    case EAssetType::Texture:  return "texture"sv;
    case EAssetType::TextureContainer: return "container"sv;
    case EAssetType::UIDesc:   return "ui"sv;
    case EAssetType::Font:     return "font"sv;
    case EAssetType::Audio:    return "audio"sv;
    case EAssetType::Shader:   return "shader"sv;
    case EAssetType::Script:   return "script"sv;
    default:                   return "custom"sv;
    }
}

// ============================ 构造 ==========================================

Asset::Asset() = default;

EAssetType Asset::inferTypeFromUrl(infra::url::Url const& InUrl) noexcept
{
    std::string_view const Path = InUrl.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return EAssetType::Unknown;
    }
    std::string const Ext = lowerAscii(Path.substr(Dot + 1));

    // 表驱动(扩展名 → 类别); 之后可改为注册表式允许模块追加。
    // 注意: 这只是"直载兜底"的类别标签; 源格式导入(翻译)由 ImportService 的
    // 翻译器决定类别, 二者可以不同(如 .obj 直载 = Mesh 标签, 导入 = Mesh/Scene)。
    struct Entry {
        std::string_view Ext;
        EAssetType Type;
    };
    static constexpr Entry Table[] = {
        {"scene",    EAssetType::Scene},
        {"obj",      EAssetType::Mesh},
        {"gltf",     EAssetType::Mesh},
        {"glb",      EAssetType::Mesh},
        {"fbx",      EAssetType::Mesh},
        {"stl",      EAssetType::Mesh},
        {"ply",      EAssetType::Mesh},
        {"dae",      EAssetType::Mesh},
        {"abc",      EAssetType::Mesh},
        {"usd",      EAssetType::Mesh},
        {"usdz",     EAssetType::Mesh},
        {"vox",      EAssetType::Mesh},
        {"light",    EAssetType::Light},
        {"mat",      EAssetType::Material},
        {"material", EAssetType::Material},
        {"mtl",      EAssetType::MaterialLibrary},
        {"png",      EAssetType::Texture},
        {"jpg",      EAssetType::Texture},
        {"jpeg",     EAssetType::Texture},
        {"bmp",      EAssetType::Texture},
        {"gif",      EAssetType::Texture},
        {"webp",     EAssetType::Texture},
        {"tga",      EAssetType::Texture},
        {"hdr",      EAssetType::Texture},
        {"avif",     EAssetType::Texture},
        {"dds",      EAssetType::TextureContainer},
        {"ktx",      EAssetType::TextureContainer},
        {"ktx2",     EAssetType::TextureContainer},
        {"astc",     EAssetType::TextureContainer},
        {"uid",      EAssetType::UIDesc},
        {"ui",       EAssetType::UIDesc},
        {"ttf",      EAssetType::Font},
        {"otf",      EAssetType::Font},
        {"ttc",      EAssetType::Font},
        {"woff",     EAssetType::Font},
        {"woff2",    EAssetType::Font},
        {"wav",      EAssetType::Audio},
        {"ogg",      EAssetType::Audio},
        {"mp3",      EAssetType::Audio},
        {"flac",     EAssetType::Audio},
        {"spv",      EAssetType::Shader},
        {"vert",     EAssetType::Shader},
        {"frag",     EAssetType::Shader},
        {"hlsl",     EAssetType::Shader},
    };
    for (Entry const& E : Table) {
        if (Ext == E.Ext) {
            return E.Type;
        }
    }
    return EAssetType::Unknown;
}

Asset::Asset(infra::url::Url InUrl, EAssetType InType)
{
    Impl_->SourceUrl = std::move(InUrl);
    Impl_->Type = (InType == EAssetType::Unknown) ? inferTypeFromUrl(Impl_->SourceUrl) : InType;
}

Asset Asset::fromUrl(infra::url::Url InUrl, EAssetType InType)
{
    return Asset(std::move(InUrl), InType);
}

Asset Asset::fromBytes(infra::url::Url InUrl, EAssetType InType, std::span<std::byte const> Bytes)
{
    Asset Result(std::move(InUrl), InType);
    [[maybe_unused]] auto Loaded =
        Result.finishLoad(std::vector<std::byte>(Bytes.begin(), Bytes.end()), {});
    // finishLoad 对新构造的 Empty 资产不可能失败(唯一失败是状态守卫)。
    return Result;
}

// ============================ 生命周期 ========================================

std::expected<void, std::string>
Asset::finishLoad(std::vector<std::byte> Bytes, std::vector<infra::url::Url> Dependencies)
{
    auto& Impl = *Impl_;
    if (Impl.State == EAssetState::Loaded || Impl.State == EAssetState::Ready) {
        return std::unexpected(
            "finishLoad: asset already has bytes (" + std::string(Impl.SourceUrl.toString()) + ")");
    }
    Impl.Bytes = std::move(Bytes);
    Impl.Dependencies = std::move(Dependencies);
    Impl.PayloadHash = computePayloadHash(Impl.Bytes);
    if (!Impl.Id.isValid()) {
        Impl.Id = infra::GId::makeGuid();
    }
    Impl.State = EAssetState::Loaded;
    Impl.Error.clear();
    return {};
}

void Asset::fail(std::string Reason)
{
    auto& Impl = *Impl_;
    Impl.Error = std::move(Reason);
    Impl.State = EAssetState::Failed;
}

std::expected<void, std::string> Asset::addDependency(infra::url::Url Dependency)
{
    auto& Impl = *Impl_;
    if (Impl.State != EAssetState::Loaded && Impl.State != EAssetState::Ready) {
        return std::unexpected("addDependency: asset is not loaded");
    }
    if (!Dependency.isValid()) {
        return std::unexpected("addDependency: invalid url");
    }
    for (infra::url::Url const& Existing : Impl.Dependencies) {
        if (Existing == Dependency) {
            return {};   // 幂等: 重复依赖不重复记录
        }
    }
    if (Impl.Dependencies.size() >= 0xFFFF'FFFFull) {
        return std::unexpected("addDependency: too many dependencies");
    }
    Impl.Dependencies.push_back(std::move(Dependency));
    return {};
}

bool Asset::decodeCached() const
{
    auto& Impl = *Impl_;
    IAssetCodec* Codec = AssetCodecRegistry::instance().find(Impl.Type);
    if (!Codec) {
        Impl.Error = "no codec registered for asset type '"
                   + std::string(assetTypeName(Impl.Type)) + "'";
        Impl.State = EAssetState::Failed;
        return false;
    }
    auto Decoded = Codec->decode(*this);
    if (!Decoded) {
        Impl.Error = std::move(Decoded.error());
        Impl.State = EAssetState::Failed;
        return false;
    }
    Impl.Decoded = std::move(*Decoded);
    Impl.State = EAssetState::Ready;
    return true;
}

// ============================ 封装 ==========================================

std::expected<std::vector<std::byte>, std::string> Asset::pack() const
{
    auto const& Impl = *Impl_;
    if (Impl.State == EAssetState::Empty) {
        return std::unexpected("pack: asset has no bytes");
    }
    if (Impl.State == EAssetState::Failed) {
        return std::unexpected("pack: asset failed: " + Impl.Error);
    }
    if (Impl.Dependencies.size() > 0xFFFF'FFFFull) {
        return std::unexpected("pack: too many dependencies");
    }
    for (infra::url::Url const& Dep : Impl.Dependencies) {
        if (Dep.toString().size() > 0xFFFFu) {
            return std::unexpected("pack: dependency url too long");
        }
    }

    std::vector<std::byte> Out;
    Out.reserve(HeaderSize + Impl.Bytes.size() + Impl.Dependencies.size() * 8);

    // ① 头(64B, 先零初始化; HeaderCrc 最后回填)
    Out.resize(HeaderSize, std::byte{0});
    writeU32LE(Out.data(), AssetMagic);
    writeU16LE(Out.data() + 4, AssetVersion);
    writeU16LE(Out.data() + 6, 0);                                   // v1: 无压缩
    writeU32LE(Out.data() + 8, static_cast<uint32_t>(Impl.Type));
    writeU64LE(Out.data() + 16, Impl.Bytes.size());                  // PayloadSize
    writeU64LE(Out.data() + 24, Impl.Bytes.size());                  // RawSize == PayloadSize
    writeU64LE(Out.data() + 32, Impl.PayloadHash);
    writeU32LE(Out.data() + 40, Impl.Id.A);
    writeU32LE(Out.data() + 44, Impl.Id.B);
    writeU32LE(Out.data() + 48, Impl.Id.C);
    writeU32LE(Out.data() + 52, Impl.Id.D);
    writeU32LE(Out.data() + 56, static_cast<uint32_t>(Impl.Dependencies.size()));

    // ② 依赖表: u16 长度 + Canonical 文本
    for (infra::url::Url const& Dep : Impl.Dependencies) {
        std::string_view const Text = Dep.toString();
        Out.resize(Out.size() + 2);
        writeU16LE(Out.data() + Out.size() - 2, static_cast<uint16_t>(Text.size()));
        Out.insert(Out.end(),
                   reinterpret_cast<std::byte const*>(Text.data()),
                   reinterpret_cast<std::byte const*>(Text.data() + Text.size()));
    }

    // ③ 负载(原样追加)
    Out.insert(Out.end(), Impl.Bytes.begin(), Impl.Bytes.end());

    // ④ 回填 HeaderCrc(仅覆盖 64B 头, 自身字段为零参与计算)
    writeU32LE(Out.data() + 12,
               crc32(std::span<std::byte const>(Out.data(), HeaderSize)));
    return Out;
}

std::expected<Asset, std::string>
Asset::unpack(std::span<std::byte const> Blob, infra::url::Url Origin) noexcept
{
    // ① 头长度与魔数/版本
    if (Blob.size() < HeaderSize) {
        return std::unexpected("unpack: blob too small");
    }
    if (readU32LE(Blob, 0) != AssetMagic) {
        return std::unexpected("unpack: bad magic");
    }
    uint16_t const Version = readU16LE(Blob, 4);
    if (Version != AssetVersion) {
        return std::unexpected("unpack: unsupported version " + std::to_string(Version));
    }
    // ② 标志位: 未识别位(含 v1 未实现的压缩)显式拒绝
    uint16_t const Flags = readU16LE(Blob, 6);
    if ((Flags & ~static_cast<uint16_t>(AssetFlagCompressed)) != 0) {
        return std::unexpected("unpack: unsupported flags");
    }
    if ((Flags & AssetFlagCompressed) != 0) {
        return std::unexpected("unpack: compressed payload not supported (v1)");
    }
    // ③ HeaderCrc(自身字段清零后校验)
    uint32_t const HeaderCrc = readU32LE(Blob, 12);
    {
        std::vector<std::byte> Header(Blob.begin(), Blob.begin() + HeaderSize);
        std::fill(Header.begin() + 12, Header.begin() + 16, std::byte{0});
        if (crc32(Header) != HeaderCrc) {
            return std::unexpected("unpack: header crc mismatch");
        }
    }
    // ④ 头字段
    EAssetType const Type = static_cast<EAssetType>(readU32LE(Blob, 8));
    uint64_t const PayloadSize = readU64LE(Blob, 16);
    uint64_t const RawSize = readU64LE(Blob, 24);
    uint64_t const PayloadHash = readU64LE(Blob, 32);
    GId HeaderId{readU32LE(Blob, 40), readU32LE(Blob, 44),
                 readU32LE(Blob, 48), readU32LE(Blob, 52)};
    uint32_t const DepCount = readU32LE(Blob, 56);

    if (RawSize != PayloadSize) {   // 未压缩时两者必须一致
        return std::unexpected("unpack: raw size mismatch");
    }
    if (PayloadSize > Blob.size() - HeaderSize) {
        return std::unexpected("unpack: payload size out of bounds");
    }

    // ⑤ 依赖表(逐条界内检查)
    size_t Pos = HeaderSize;
    std::vector<infra::url::Url> Deps;
    Deps.reserve(DepCount > 4096 ? 4096 : DepCount);
    for (uint32_t I = 0; I < DepCount; ++I) {
        if (Pos + 2 > Blob.size()) {
            return std::unexpected("unpack: truncated dependency table");
        }
        uint16_t const Len = readU16LE(Blob, Pos);
        Pos += 2;
        if (Pos + Len > Blob.size()) {
            return std::unexpected("unpack: truncated dependency entry");
        }
        infra::url::Url Dep = infra::url::Url::parse(std::string_view(
            reinterpret_cast<char const*>(Blob.data() + Pos), Len));
        if (!Dep.isValid()) {
            return std::unexpected("unpack: invalid dependency url");
        }
        Deps.push_back(std::move(Dep));
        Pos += Len;
    }

    // ⑥ 负载界内 + 内容哈希
    if (Blob.size() - Pos != PayloadSize) {
        return std::unexpected("unpack: payload size mismatch");
    }
    std::span<std::byte const> const Payload = Blob.subspan(Pos);
    if (computePayloadHash(Payload) != PayloadHash) {
        return std::unexpected("unpack: payload hash mismatch");
    }

    // ⑦ 组装(来源 Url 由调用方注入; 身份取封装内 Id, 全零则补发)
    Asset Result = Asset::fromUrl(std::move(Origin), Type);
    auto Load = Result.finishLoad(
        std::vector<std::byte>(Payload.begin(), Payload.end()), std::move(Deps));
    if (!Load) {
        return std::unexpected(std::move(Load.error()));
    }
    if (HeaderId.isValid()) {
        Result.Impl_->Id = HeaderId;
    }
    return Result;
}

} // namespace infra::asset
