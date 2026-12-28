// ============================================================================
// ITranslator.cpp — 翻译器注册表实现 + ImportError 诊断名
// ============================================================================

#include <infra/asset/translators/ITranslator.hpp>

namespace infra::asset{
std::string_view importErrorCodeName(EImportErrorCode Code) noexcept {
    using namespace std::string_view_literals;
    switch (Code) {
        case EImportErrorCode::None:
            return "none"sv;
        case EImportErrorCode::NoTranslator:
            return "noTranslator"sv;
        case EImportErrorCode::Cancelled:
            return "cancelled"sv;
        case EImportErrorCode::InvalidInput:
            return "invalidInput"sv;
        case EImportErrorCode::LimitExceeded:
            return "limitExceeded"sv;
        case EImportErrorCode::TranslateFailed:
            return "translateFailed"sv;
        case EImportErrorCode::StepFailed:
            return "stepFailed"sv;
        case EImportErrorCode::CacheIoFailed:
            return "cacheIoFailed"sv;
        case EImportErrorCode::DatabaseIoFailed:
            return "databaseIoFailed"sv;
        case EImportErrorCode::Unsupported:
            return "unsupported"sv;
        default:
            return "unknown"sv;
    }
}

std::string_view importStageName(EImportStage Stage) noexcept {
    using namespace std::string_view_literals;
    switch (Stage) {
        case EImportStage::None:
            return "none"sv;
        case EImportStage::Probe:
            return "probe"sv;
        case EImportStage::Translate:
            return "translate"sv;
        case EImportStage::Pipeline:
            return "pipeline"sv;
        case EImportStage::Build:
            return "build"sv;
        case EImportStage::Commit:
            return "commit"sv;
        default:
            return "unknown"sv;
    }
}

bool TranslatorRegistry::add(std::unique_ptr<ITranslator> Translator) {
    if (!Translator) {
        return false;
    }
    for (auto const &Existing: Translators) {
        if (Existing->getTranslatorId() == Translator->getTranslatorId()) {
            return false;
        }
    }
    Translators.push_back(std::move(Translator));
    return true;
}

ITranslator *TranslatorRegistry::findFor(infra::Url const &Source, std::span<std::byte const> HeadBytes) const noexcept {
    for (auto const &Translator: Translators) {
        if (Translator->handles(Source, HeadBytes)) {
            return Translator.get();
        }
    }
    return nullptr;
}
} // namespace infra::asset
