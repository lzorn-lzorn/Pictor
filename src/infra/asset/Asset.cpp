// ============================================================================
// Asset.cpp — 全引擎统一资产容器实现
// ============================================================================
//
// 二进制格式与状态机语义见 Asset.hpp 头注释。实现要点:
//   * 头部定长 96B, 全部多字节字段显式小端读写(无结构体 memcpy, 规避
//     对齐/端序坑); HeaderCrc 用标准 crc32(多项式 0xEDB88320);
//   * 依赖表/节表逐条界内校验后才接受任何偏移, 恶意/腐坏输入不会越界读;
//   * unpack 对未知 flag 位/节类别显式拒绝(前向兼容的失败必须可见);
//   * v1 不实现压缩: 负载原样存储, Compressed 位被 unpack 拒绝;
//   * 内容身份 = BLAKE3-256(ContentId), 兼完整性校验与内容寻址去重。

#include <infra/asset/Asset.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace infra::asset {

namespace {

inline constexpr uint32_t AssetMagic = 0x32534150u;   // 'PAS2'
inline constexpr uint16_t AssetVersion = 1;
inline constexpr size_t HeaderSize = 96;
inline constexpr uint32_t MainPayloadSectionKind = 0xFFFF'0001u;
inline constexpr size_t SectionEntrySize = 32;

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
    case EAssetType::MaterialLibrary: return "materialLibrary"sv;
    case EAssetType::DataTable: return "datatable"sv;
    case EAssetType::Video:    return "video"sv;
    case EAssetType::Skeleton: return "skeleton"sv;
    case EAssetType::Animation: return "animation"sv;
    default:                   return "custom"sv;
    }
}

// ============================ 构造 ==========================================

Asset::Asset() = default;

EAssetType Asset::inferTypeFromUrl(infra::Url const& InUrl) noexcept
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
        {"csv",      EAssetType::DataTable},
        {"xlsx",     EAssetType::DataTable},
        {"xls",      EAssetType::DataTable},
        {"mp4",      EAssetType::Video},
        {"webm",     EAssetType::Video},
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

Asset::Asset(infra::Url InUrl, EAssetType InType)
{
    ImplPtr->SourceUrl = std::move(InUrl);
    ImplPtr->Type = (InType == EAssetType::Unknown) ? inferTypeFromUrl(ImplPtr->SourceUrl) : InType;
}

Asset Asset::fromUrl(infra::Url InUrl, EAssetType InType)
{
    return Asset(std::move(InUrl), InType);
}

Asset Asset::fromBytes(infra::Url InUrl, EAssetType InType, std::span<std::byte const> Bytes)
{
    Asset Result(std::move(InUrl), InType);
    [[maybe_unused]] auto Loaded =
        Result.finishLoad(std::vector<std::byte>(Bytes.begin(), Bytes.end()), {});
    // finishLoad 对新构造的 Empty 资产不可能失败(唯一失败是状态守卫)。
    return Result;
}

// ============================ 生命周期 ========================================

std::expected<void, std::string>
Asset::finishLoad(std::vector<std::byte> Bytes, std::vector<AssetDependency> Dependencies)
{
    auto& Impl = *ImplPtr;
    if (Impl.State == EAssetState::Loaded || Impl.State == EAssetState::Ready) {
        return std::unexpected(
            "finishLoad: asset already has bytes (" + std::string(Impl.SourceUrl.toString()) + ")");
    }
    Impl.Bytes = std::move(Bytes);
    Impl.Dependencies = std::move(Dependencies);
    Impl.PayloadContentId = ContentId::compute(Impl.Bytes);
    if (!Impl.Id.isValid()) {
        Impl.Id = infra::GId::makeGuid();
    }
    Impl.State = EAssetState::Loaded;
    Impl.Error.clear();
    return {};
}

void Asset::markLoading()
{
    auto& Impl = *ImplPtr;
    if (Impl.State == EAssetState::Empty) {
        Impl.State = EAssetState::Loading;
    }
}

void Asset::fail(std::string Reason)
{
    auto& Impl = *ImplPtr;
    Impl.Error = std::move(Reason);
    Impl.State = EAssetState::Failed;
}

std::expected<void, std::string> Asset::addDependency(infra::Url Dependency,
                                                      EAssetDependencyRole Role,
                                                      uint64_t ContentHash)
{
    auto& Impl = *ImplPtr;
    if (Impl.State != EAssetState::Loaded && Impl.State != EAssetState::Ready) {
        return std::unexpected("addDependency: asset is not loaded");
    }
    if (!Dependency.isValid()) {
        return std::unexpected("addDependency: invalid url");
    }
    for (AssetDependency const& Existing : Impl.Dependencies) {
        if (Existing.UrlValue == Dependency && Existing.Role == Role) {
            return {};   // 幂等: 同 (Url, Role) 依赖不重复记录
        }
    }
    if (Impl.Dependencies.size() >= 0xFFFF'FFFFull) {
        return std::unexpected("addDependency: too many dependencies");
    }
    Impl.Dependencies.push_back({Role, std::move(Dependency), ContentHash});
    return {};
}

std::expected<void, std::string> Asset::removeDependency(infra::Url const& Dependency)
{
    auto& Impl = *ImplPtr;
    if (Impl.State != EAssetState::Loaded && Impl.State != EAssetState::Ready) {
        return std::unexpected("removeDependency: asset is not loaded");
    }
    // 移除该 Url 的全部角色边(依赖移除语义按目标定位, 不按角色筛选)
    size_t const Before = Impl.Dependencies.size();
    std::erase_if(Impl.Dependencies, [&](AssetDependency const& Existing) {
        return Existing.UrlValue == Dependency;
    });
    if (Impl.Dependencies.size() == Before) {
        return std::unexpected("removeDependency: no such dependency");
    }
    return {};
}

bool Asset::decodeCached() const
{
    auto& Impl = *ImplPtr;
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

// ============================ 运行期编辑 ======================================

Asset Asset::clone(infra::Url NewUrl) const
{
    auto const& Impl = *ImplPtr;
    Asset Result(std::move(NewUrl), Impl.Type);
    if (Impl.State == EAssetState::Loaded || Impl.State == EAssetState::Ready) {
        // finishLoad 补发新身份(不携带 Impl.Id); 依赖与负载深拷贝
        [[maybe_unused]] auto Loaded = Result.finishLoad(Impl.Bytes, Impl.Dependencies);
    }
    return Result;
}

void Asset::unloadPayload()
{
    auto& Impl = *ImplPtr;
    if (Impl.State == EAssetState::Empty) {
        return;
    }
    Impl.Bytes.clear();
    Impl.Dependencies.clear();
    Impl.PayloadContentId = ContentId::none();
    Impl.Decoded = infra::Any{};
    Impl.State = EAssetState::Empty;
    Impl.Error.clear();
}

void Asset::unloadDecoded()
{
    auto& Impl = *ImplPtr;
    if (Impl.State == EAssetState::Ready) {
        Impl.Decoded = infra::Any{};
        Impl.State = EAssetState::Loaded;
    }
}

// ============================ 封装 ==========================================

std::expected<std::vector<std::byte>, std::string> Asset::pack() const
{
    auto const& Impl = *ImplPtr;
    if (Impl.State == EAssetState::Empty) {
        return std::unexpected("pack: asset has no bytes");
    }
    if (Impl.State == EAssetState::Loading) {
        return std::unexpected("pack: asset still loading");
    }
    if (Impl.State == EAssetState::Failed) {
        return std::unexpected("pack: asset failed: " + Impl.Error);
    }
    if (Impl.Dependencies.size() > 0xFFFF'FFFFull) {
        return std::unexpected("pack: too many dependencies");
    }
    for (AssetDependency const& Dep : Impl.Dependencies) {
        if (Dep.UrlValue.toString().size() > 0xFFFFu) {
            return std::unexpected("pack: dependency url too long");
        }
    }

    // 依赖表字节数(每条 12B 头 + url 字节)
    size_t DepsSize = 0;
    for (AssetDependency const& Dep : Impl.Dependencies) {
        DepsSize += 12 + Dep.UrlValue.toString().size();
    }
    uint64_t const SectionTableOffset = HeaderSize + DepsSize;
    constexpr uint32_t SectionCount = 1;
    uint64_t const PayloadOffset = SectionTableOffset + SectionEntrySize * SectionCount;

    std::vector<std::byte> Out;
    Out.reserve(static_cast<size_t>(PayloadOffset) + Impl.Bytes.size());

    // ① 头(96B, 先零初始化; HeaderCrc 最后回填)
    Out.resize(HeaderSize, std::byte{0});
    writeU32LE(Out.data(), AssetMagic);
    writeU16LE(Out.data() + 4, AssetVersion);
    writeU16LE(Out.data() + 6, 0);                                   // v1: 无压缩
    writeU32LE(Out.data() + 8, static_cast<uint32_t>(Impl.Type));
    writeU64LE(Out.data() + 16, Impl.Bytes.size());                  // PayloadSize
    writeU64LE(Out.data() + 24, Impl.Bytes.size());                  // RawSize == PayloadSize
    for (size_t Index = 0; Index < Impl.PayloadContentId.Bytes.size(); ++Index) {
        Out[32 + Index] = static_cast<std::byte>(Impl.PayloadContentId.Bytes[Index]);
    }
    writeU32LE(Out.data() + 64, Impl.Id.A);
    writeU32LE(Out.data() + 68, Impl.Id.B);
    writeU32LE(Out.data() + 72, Impl.Id.C);
    writeU32LE(Out.data() + 76, Impl.Id.D);
    writeU32LE(Out.data() + 80, static_cast<uint32_t>(Impl.Dependencies.size()));
    writeU32LE(Out.data() + 84, SectionCount);
    writeU64LE(Out.data() + 88, SectionTableOffset);

    // ② 依赖表: { u16 Role, u16 UrlLen, Url 字节, u64 ContentHash }
    for (AssetDependency const& Dep : Impl.Dependencies) {
        std::string_view const Text = Dep.UrlValue.toString();
        Out.resize(Out.size() + 12);
        std::byte* Entry = Out.data() + Out.size() - 12;
        writeU16LE(Entry, static_cast<uint16_t>(Dep.Role));
        writeU16LE(Entry + 2, static_cast<uint16_t>(Text.size()));
        Out.insert(Out.end(),
                   reinterpret_cast<std::byte const*>(Text.data()),
                   reinterpret_cast<std::byte const*>(Text.data() + Text.size()));
        std::byte* HashSlot = Out.data() + (Out.size() - Text.size() - 12) + 4;
        writeU64LE(HashSlot, Dep.ContentHash);
    }

    // ③ 节表(1 条主负载节)
    Out.resize(Out.size() + SectionEntrySize, std::byte{0});
    std::byte* Section = Out.data() + SectionTableOffset;
    writeU32LE(Section, MainPayloadSectionKind);
    writeU64LE(Section + 8, PayloadOffset);
    writeU64LE(Section + 16, Impl.Bytes.size());
    writeU64LE(Section + 24, Impl.Bytes.size());

    // ④ 负载(原样追加)
    Out.insert(Out.end(), Impl.Bytes.begin(), Impl.Bytes.end());

    // ⑤ 回填 HeaderCrc(仅覆盖 96B 头, 自身字段为零参与计算)
    writeU32LE(Out.data() + 12,
               crc32(std::span<std::byte const>(Out.data(), HeaderSize)));
    return Out;
}

std::expected<Asset, std::string>
Asset::unpack(std::span<std::byte const> Blob, infra::Url Origin) noexcept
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
    if (Flags != 0) {
        return std::unexpected("unpack: unsupported flags");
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
    ContentId HeaderContentId;
    for (size_t Index = 0; Index < HeaderContentId.Bytes.size(); ++Index) {
        HeaderContentId.Bytes[Index] =
            static_cast<uint8_t>(std::to_integer<uint8_t>(Blob[32 + Index]));
    }
    GId HeaderId{readU32LE(Blob, 64), readU32LE(Blob, 68),
                 readU32LE(Blob, 72), readU32LE(Blob, 76)};
    uint32_t const DepCount = readU32LE(Blob, 80);
    uint32_t const SectionCount = readU32LE(Blob, 84);
    uint64_t const SectionTableOffset = readU64LE(Blob, 88);

    if (RawSize != PayloadSize) {   // 未压缩时两者必须一致
        return std::unexpected("unpack: raw size mismatch");
    }
    if (SectionCount == 0 || SectionCount > 64) {
        return std::unexpected("unpack: bad section count");
    }
    if (SectionTableOffset < HeaderSize || SectionTableOffset > Blob.size()) {
        return std::unexpected("unpack: section table offset out of bounds");
    }

    // ⑤ 依赖表(逐条界内检查; 位于头之后、节表之前)
    size_t Pos = HeaderSize;
    std::vector<AssetDependency> Deps;
    Deps.reserve(DepCount > 4096 ? 4096 : DepCount);
    for (uint32_t I = 0; I < DepCount; ++I) {
        if (Pos + 12 > SectionTableOffset) {
            return std::unexpected("unpack: truncated dependency table");
        }
        uint16_t const Role = readU16LE(Blob, Pos);
        uint16_t const Len = readU16LE(Blob, Pos + 2);
        uint64_t const DepHash = readU64LE(Blob, Pos + 4);
        Pos += 12;
        if (Pos + Len > SectionTableOffset) {
            return std::unexpected("unpack: truncated dependency entry");
        }
        infra::Url Dep = infra::Url::parse(std::string_view(
            reinterpret_cast<char const*>(Blob.data() + Pos), Len));
        if (!Dep.isValid()) {
            return std::unexpected("unpack: invalid dependency url");
        }
        Deps.push_back({static_cast<EAssetDependencyRole>(Role), std::move(Dep), DepHash});
        Pos += Len;
    }

    // ⑥ 节表(逐条界内检查; v1 恰一条主负载节)
    if (Pos != SectionTableOffset) {
        return std::unexpected("unpack: dependency table size mismatch");
    }
    size_t PayloadOffset = 0;
    for (uint32_t I = 0; I < SectionCount; ++I) {
        size_t const Entry = Pos + static_cast<size_t>(I) * SectionEntrySize;
        if (Entry + SectionEntrySize > Blob.size()) {
            return std::unexpected("unpack: truncated section table");
        }
        uint32_t const Kind = readU32LE(Blob, Entry);
        uint64_t const Offset = readU64LE(Blob, Entry + 8);
        uint64_t const Size = readU64LE(Blob, Entry + 16);
        uint64_t const SectionRawSize = readU64LE(Blob, Entry + 24);
        uint8_t const SectionFlags = static_cast<uint8_t>(Blob[Entry + 28]);
        if (SectionFlags != 0) {
            return std::unexpected("unpack: unsupported section flags");
        }
        if (Kind == MainPayloadSectionKind) {
            if (I != 0 || Size != PayloadSize || SectionRawSize != PayloadSize) {
                return std::unexpected("unpack: main payload section size mismatch");
            }
            PayloadOffset = static_cast<size_t>(Offset);
        } else {
            return std::unexpected("unpack: unknown section kind");
        }
    }
    if (PayloadOffset > Blob.size() || PayloadSize > Blob.size() - PayloadOffset) {
        return std::unexpected("unpack: payload out of bounds");
    }

    // ⑦ 负载界内 + 内容身份(BLAKE3-256)
    std::span<std::byte const> const Payload = Blob.subspan(PayloadOffset, static_cast<size_t>(PayloadSize));
    if (ContentId::compute(Payload) != HeaderContentId) {
        return std::unexpected("unpack: payload content id mismatch");
    }

    // ⑧ 组装(来源 Url 由调用方注入; 身份取封装内 Id, 全零则补发)
    Asset Result = Asset::fromUrl(std::move(Origin), Type);
    auto Load = Result.finishLoad(
        std::vector<std::byte>(Payload.begin(), Payload.end()), std::move(Deps));
    if (!Load) {
        return std::unexpected(std::move(Load.error()));
    }
    if (HeaderId.isValid()) {
        Result.ImplPtr->Id = HeaderId;
    }
    return Result;
}

} // namespace infra::asset
