// ============================================================================
// PasTranslator.cpp — 引擎自导入翻译器实现
// ============================================================================

#include <infra/asset/translators/PasTranslator.hpp>

#include <initializer_list>
#include <string>

namespace infra::asset {

namespace {

inline constexpr uint32_t PasMagic = 0x31534150u;   // 'PAS1'

[[nodiscard]] bool hasAnyExtension(infra::url::Url const& Source,
                                   std::initializer_list<std::string_view> Extensions) noexcept
{
    std::string_view const Path = Source.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return false;
    }
    std::string_view const Ext = Path.substr(Dot + 1);
    for (std::string_view const Candidate : Extensions) {
        if (Ext.size() == Candidate.size()) {
            bool Match = true;
            for (size_t Index = 0; Index < Ext.size(); ++Index) {
                char Left = Ext[Index];
                char Right = Candidate[Index];
                if (Left >= 'A' && Left <= 'Z') {
                    Left = static_cast<char>(Left - 'A' + 'a');
                }
                if (Right >= 'A' && Right <= 'Z') {
                    Right = static_cast<char>(Right - 'A' + 'a');
                }
                if (Left != Right) {
                    Match = false;
                    break;
                }
            }
            if (Match) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

bool PasTranslator::handles(infra::url::Url const& Source,
                            std::span<std::byte const> HeadBytes) const noexcept
{
    if (HeadBytes.size() >= 4) {
        uint32_t Magic = static_cast<uint32_t>(std::to_integer<uint8_t>(HeadBytes[0]))
                       | (static_cast<uint32_t>(std::to_integer<uint8_t>(HeadBytes[1])) << 8)
                       | (static_cast<uint32_t>(std::to_integer<uint8_t>(HeadBytes[2])) << 16)
                       | (static_cast<uint32_t>(std::to_integer<uint8_t>(HeadBytes[3])) << 24);
        if (Magic == PasMagic) {
            return true;
        }
    }
    return hasAnyExtension(Source, {"pas", "asset"});
}

std::expected<Asset, ImportError>
PasTranslator::translate(infra::url::Url Source, std::span<std::byte const> Bytes,
                         TranslateContext const& Context)
{
    if (Bytes.size() > Context.Limits.MaxSourceBytes) {
        return std::unexpected(makeImportError(
            EImportErrorCode::LimitExceeded, EImportStage::Translate,
            "pas: source exceeds MaxSourceBytes"));
    }
    auto Unpacked = Asset::unpack(Bytes, Source);
    if (!Unpacked) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "pas: " + Unpacked.error()));
    }
    Asset Result = std::move(*Unpacked);
    Context.Diagnostics.push_back(
        "pas: 自导入解包成功, 类别=" + std::string(assetTypeName(Result.type()))
        + ", 依赖=" + std::to_string(Result.dependencies().size()));
    return Result;
}

} // namespace infra::asset
