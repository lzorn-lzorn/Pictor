// ============================================================================
// MtlTranslator.cpp — Wavefront MTL 文本翻译器实现
// ============================================================================
//
// 语法子集与确定性契约见 MtlTranslator.hpp。实现要点:
//   * 手动行扫描(不依赖 locale): 每行一个 string_view, 空白为 ' '/'\t'/'\r';
//   * 数值解析用 std::from_chars(无 locale 依赖、快速、失败显式);
//   * 贴图路径: '\' → '/'(OBJ/MTL 为 Windows 导出惯例), 并登记依赖;
//   * 每 1024 行检查 stop_token; 诊断上限 100 条后截断。

#include <infra/asset/translators/MtlTranslator.hpp>

#include <infra/asset/material/MtlData.hpp>

#include <charconv>
#include <string>
#include <string_view>
#include <vector>

namespace infra::asset {

namespace {

inline constexpr size_t MaxDiagnostics = 100;
inline constexpr size_t MaxLineBytes = 65536;
inline constexpr size_t StopCheckInterval = 1024;
inline constexpr uint32_t MaxMaterials = 65536;

/** @brief 单材质累积器(重名合并 = 后出现覆盖数值)。 */
struct MaterialBuilder {
    MtlMaterial Data;
    size_t FirstLine{0};
};

[[nodiscard]] bool isSpace(char C) noexcept
{
    return C == ' ' || C == '\t' || C == '\r';
}

/** @brief 追加诊断(上限后截断, 截断只提示一次)。 */
void addDiagnostic(TranslateContext const& Context, std::vector<std::string>& Out,
                   size_t LineNumber, std::string Message, bool& Overflow)
{
    if (Out.size() >= MaxDiagnostics) {
        if (!Overflow) {
            Overflow = true;
            Out.push_back("mtl: 诊断过多, 后续告警已截断");
        }
        return;
    }
    Out.push_back("mtl: 行 " + std::to_string(LineNumber) + ": " + std::move(Message));
}

[[nodiscard]] bool parseFloat(std::string_view Token, float& Out) noexcept
{
    char const* Begin = Token.data();
    char const* End = Begin + Token.size();
    auto Result = std::from_chars(Begin, End, Out);
    return Result.ec == std::errc{} && Result.ptr == End;
}

[[nodiscard]] bool parseUInt(std::string_view Token, uint32_t& Out) noexcept
{
    char const* Begin = Token.data();
    char const* End = Begin + Token.size();
    auto Result = std::from_chars(Begin, End, Out);
    return Result.ec == std::errc{} && Result.ptr == End;
}

/** @brief 归一贴图路径('\' → '/'), 并返回相对 MTL 目录的本地依赖路径。 */
[[nodiscard]] std::string normalizeTexturePath(std::string_view Raw)
{
    std::string Out(Raw);
    for (char& C : Out) {
        if (C == '\\') {
            C = '/';
        }
    }
    return Out;
}

/** @brief MTL 目录 + 贴图相对路径 → 依赖 Url(绝对/相对均交由 Url 规范化)。 */
[[nodiscard]] infra::Url makeTextureUrl(infra::Url const& Source,
                                             std::string_view NormalizedPath)
{
    std::string_view const SourcePath = Source.path();
    size_t const Slash = SourcePath.find_last_of('/');
    if (Slash == std::string_view::npos) {
        return infra::Url::fromFile(NormalizedPath);
    }
    std::string Joined(SourcePath.substr(0, Slash + 1));
    Joined.append(NormalizedPath);
    return infra::Url::fromFile(Joined);
}

} // namespace

bool MtlTranslator::handles(infra::Url const& Source,
                            std::span<std::byte const> HeadBytes) const noexcept
{
    (void)HeadBytes;   // MTL 为纯文本, 无可靠魔数: 按扩展名认领
    std::string_view const Path = Source.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return false;
    }
    std::string_view const Ext = Path.substr(Dot + 1);
    char const Lower[3] = {
        Ext.size() > 0 && Ext[0] >= 'A' && Ext[0] <= 'Z' ? static_cast<char>(Ext[0] - 'A' + 'a') : Ext[0],
        Ext.size() > 1 && Ext[1] >= 'A' && Ext[1] <= 'Z' ? static_cast<char>(Ext[1] - 'A' + 'a') : Ext[1],
        Ext.size() > 2 && Ext[2] >= 'A' && Ext[2] <= 'Z' ? static_cast<char>(Ext[2] - 'A' + 'a') : Ext[2],
    };
    return Lower[0] == 'm' && Lower[1] == 't' && Lower[2] == 'l';
}

std::expected<Asset, ImportError>
MtlTranslator::translate(infra::Url Source, std::span<std::byte const> Bytes,
                         TranslateContext const& Context)
{
    if (Bytes.size() > Context.Limits.MaxSourceBytes) {
        return std::unexpected(makeImportError(
            EImportErrorCode::LimitExceeded, EImportStage::Translate,
            "mtl: source exceeds MaxSourceBytes"));
    }

    std::vector<MaterialBuilder> Materials;
    MaterialBuilder* Current = nullptr;
    std::vector<AssetDependency> Dependencies;
    bool DiagnosticOverflow = false;
    std::string_view const Text(reinterpret_cast<char const*>(Bytes.data()), Bytes.size());
    size_t LineStart = 0;
    size_t LineNumber = 0;
    while (LineStart <= Text.size()) {
        size_t const LineEnd = Text.find('\n', LineStart);
        std::string_view const Line = Text.substr(
            LineStart, (LineEnd == std::string_view::npos ? Text.size() : LineEnd) - LineStart);
        LineStart = LineEnd == std::string_view::npos ? Text.size() + 1 : LineEnd + 1;
        ++LineNumber;

        if (LineNumber % StopCheckInterval == 0 && Context.Stop.stop_requested()) {
            return std::unexpected(makeImportError(
                EImportErrorCode::Cancelled, EImportStage::Translate, "mtl: cancelled"));
        }
        if (Line.size() > MaxLineBytes) {
            addDiagnostic(Context, Context.Diagnostics, LineNumber, "行过长, 已跳过",
                          DiagnosticOverflow);
            continue;
        }

        // 分词
        size_t Cursor = 0;
        while (Cursor < Line.size() && isSpace(Line[Cursor])) {
            ++Cursor;
        }
        if (Cursor >= Line.size() || Line[Cursor] == '#') {
            continue;
        }
        std::vector<std::string_view> Tokens;
        while (Cursor < Line.size()) {
            if (isSpace(Line[Cursor])) {
                ++Cursor;
                continue;
            }
            if (Line[Cursor] == '#') {
                break;
            }
            size_t const TokenStart = Cursor;
            while (Cursor < Line.size() && !isSpace(Line[Cursor]) && Line[Cursor] != '#') {
                ++Cursor;
            }
            Tokens.push_back(Line.substr(TokenStart, Cursor - TokenStart));
        }
        if (Tokens.empty()) {
            continue;
        }

        std::string_view const Keyword = Tokens[0];
        if (Keyword == "newmtl") {
            if (Tokens.size() < 2 || Tokens[1].empty()) {
                addDiagnostic(Context, Context.Diagnostics, LineNumber, "newmtl 缺少名称", DiagnosticOverflow);
                Current = nullptr;
                continue;
            }
            MaterialBuilder* Existing = nullptr;
            for (MaterialBuilder& Material : Materials) {
                if (Material.Data.Name == Tokens[1]) {
                    Existing = &Material;
                    break;
                }
            }
            if (Existing) {
                Existing->FirstLine = LineNumber;
                Current = Existing;
            } else {
                if (Materials.size() >= MaxMaterials) {
                    return std::unexpected(makeImportError(
                        EImportErrorCode::LimitExceeded, EImportStage::Translate,
                        "mtl: 材质数超过上限 " + std::to_string(MaxMaterials)));
                }
                Materials.push_back(MaterialBuilder{});
                Materials.back().Data.Name = std::string(Tokens[1]);
                Materials.back().FirstLine = LineNumber;
                Current = &Materials.back();
            }
        } else if (Current == nullptr) {
            // 材质块外的键(部分导出器会先声明贴图再 newmtl): 宽容跳过。
            continue;
        } else if (Keyword == "Ka" || Keyword == "Kd" || Keyword == "Ks" || Keyword == "Ke") {
            if (Tokens.size() < 4) {
                addDiagnostic(Context, Context.Diagnostics, LineNumber,
                              std::string(Keyword) + " 缺少 3 分量", DiagnosticOverflow);
                continue;
            }
            std::array<float, 3>* Target = Keyword == "Ka" ? &Current->Data.Ka
                                         : Keyword == "Kd" ? &Current->Data.Kd
                                         : Keyword == "Ks" ? &Current->Data.Ks
                                                           : &Current->Data.Ke;
            bool Ok = true;
            for (size_t I = 0; I < 3; ++I) {
                Ok = parseFloat(Tokens[I + 1], (*Target)[I]) && Ok;
            }
            if (!Ok) {
                addDiagnostic(Context, Context.Diagnostics, LineNumber,
                              std::string(Keyword) + " 分量不是浮点数", DiagnosticOverflow);
            }
        } else if (Keyword == "Ns" || Keyword == "Ni" || Keyword == "d" || Keyword == "Tr") {
            if (Tokens.size() < 2 || !parseFloat(Tokens[1], Current->Data.*
                    (Keyword == "Ns" ? &MtlMaterial::Ns
                     : Keyword == "Ni" ? &MtlMaterial::Ni
                     : Keyword == "d"  ? &MtlMaterial::d
                                       : &MtlMaterial::Tr))) {
                addDiagnostic(Context, Context.Diagnostics, LineNumber,
                              std::string(Keyword) + " 不是浮点数", DiagnosticOverflow);
            }
        } else if (Keyword == "illum") {
            if (Tokens.size() < 2 || !parseUInt(Tokens[1], Current->Data.Illum)) {
                addDiagnostic(Context, Context.Diagnostics, LineNumber, "illum 不是整数", DiagnosticOverflow);
            }
        } else if (Keyword == "map_Ka" || Keyword == "map_Kd" || Keyword == "map_d"
                   || Keyword == "map_Ks" || Keyword == "map_Ns" || Keyword == "map_bump"
                   || Keyword == "bump") {
            if (Tokens.size() < 2 || Tokens[1].empty()) {
                addDiagnostic(Context, Context.Diagnostics, LineNumber,
                              std::string(Keyword) + " 缺少路径", DiagnosticOverflow);
                continue;
            }
            std::string const Path = normalizeTexturePath(Tokens[1]);
            if (Keyword == "map_Ka") {
                Current->Data.MapKa = Path;
            } else if (Keyword == "map_Kd") {
                Current->Data.MapKd = Path;
            } else if (Keyword == "map_d") {
                Current->Data.MapD = Path;
            } else if (Keyword == "map_Ks") {
                Current->Data.MapKs = Path;
            } else if (Keyword == "map_Ns") {
                Current->Data.MapNs = Path;
            } else {
                Current->Data.MapBump = Path;   // map_bump / bump 同一槽
            }
            infra::Url const Dependency = makeTextureUrl(Source, Path);
            if (Dependency.isValid()) {
                Dependencies.push_back({EAssetDependencyRole::TextureBinding, Dependency, 0});
            }
        }
        // Tf/其他关键字: 静默忽略(扩展面保持宽容)。
    }

    if (Materials.empty()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "mtl: 文件不含任何 newmtl 材质"));
    }

    MtlData Data;
    std::string_view const SourcePath = Source.path();
    size_t const Slash = SourcePath.find_last_of('/');
    size_t const Dot = SourcePath.find_last_of('.');
    if (Dot != std::string_view::npos && (Slash == std::string_view::npos || Dot > Slash)) {
        Data.Name = std::string(SourcePath.substr(0, Dot));
    } else {
        Data.Name = "materials";
    }
    Data.Materials.reserve(Materials.size());
    for (MaterialBuilder& Material : Materials) {
        Data.Materials.push_back(std::move(Material.Data));
    }

    auto Blob = Data.serialize();
    if (!Blob) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "mtl: 材质库序列化失败: " + Blob.error()));
    }

    Asset Result(Source, EAssetType::MaterialLibrary);
    auto Finished = Result.finishLoad(std::move(*Blob), std::move(Dependencies));
    if (!Finished) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "mtl: 资产封装失败: " + Finished.error()));
    }
    return Result;
}

} // namespace infra::asset
