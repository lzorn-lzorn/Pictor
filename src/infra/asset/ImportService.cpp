// ============================================================================
// ImportService.cpp — 导入编排实现
// ============================================================================

#include <infra/asset/ImportService.hpp>

#include <infra/asset/pipeline/ValidateMeshStep.hpp>
#include <infra/math/Hash.hpp>

#include <chrono>
#include <fstream>
#include <string>
#include <utility>

namespace infra::asset {

namespace {

inline constexpr size_t ProbeHeadBytes = 64;

[[nodiscard]] uint64_t hashBytes(std::span<std::byte const> Bytes) noexcept
{
    return infra::hash::fnv1a64(
        reinterpret_cast<uint8_t const*>(Bytes.data()), Bytes.size());
}

/** @brief 规范化 Url 文本 → 依赖记录字符串。 */
[[nodiscard]] std::string toDependencyText(Url const& Dependency)
{
    return std::string(Dependency.toString());
}

} // namespace

// ============================ CacheKey =======================================

std::string CacheKey::hex() const
{
    static constexpr char Digits[] = "0123456789abcdef";
    std::string Out(16, '0');
    for (size_t Index = 0; Index < 16; ++Index) {
        Out[15 - Index] = Digits[(Value >> (Index * 4)) & 0xF];
    }
    return Out;
}

CacheKey CacheKey::compute(uint64_t SourceHash, std::string_view TranslatorId,
                           uint32_t TranslatorVersion, uint64_t SettingsHash,
                           uint64_t PipelineHash)
{
    // 规范字节流: 'A' 'K' '1' 标签 → 各分量小端 + 0xFF 分隔 → FNV-1a64。
    // 分隔符避免相邻分量拼接歧义; 分量顺序固定即语义固定。
    std::vector<uint8_t> Canonical;
    Canonical.reserve(64 + TranslatorId.size());
    Canonical.push_back('A');
    Canonical.push_back('K');
    Canonical.push_back('1');
    Canonical.push_back(0xFF);

    auto AppendU64 = [&](uint64_t Value) {
        for (int Shift = 0; Shift < 64; Shift += 8) {
            Canonical.push_back(static_cast<uint8_t>((Value >> Shift) & 0xFFu));
        }
        Canonical.push_back(0xFF);
    };
    AppendU64(SourceHash);
    Canonical.insert(Canonical.end(),
                     reinterpret_cast<uint8_t const*>(TranslatorId.data()),
                     reinterpret_cast<uint8_t const*>(TranslatorId.data() + TranslatorId.size()));
    Canonical.push_back(0xFF);
    for (int Shift = 0; Shift < 32; Shift += 8) {
        Canonical.push_back(static_cast<uint8_t>((TranslatorVersion >> Shift) & 0xFFu));
    }
    Canonical.push_back(0xFF);
    AppendU64(SettingsHash);
    AppendU64(PipelineHash);
    return CacheKey{infra::hash::fnv1a64(Canonical.data(), Canonical.size())};
}

// ============================ PipelineConfig =================================

PipelineConfig PipelineConfig::defaults()
{
    PipelineConfig Config;

    Pipeline MeshPipeline;
    MeshPipeline.setPipelineId("mesh.v1");
    MeshPipeline.addStep(std::make_unique<ValidateMeshStep>());
    Config.PerType.emplace_back(EAssetType::Mesh, std::move(MeshPipeline));

    Pipeline ScenePipeline;
    ScenePipeline.setPipelineId("scene.v1");
    ScenePipeline.addStep(std::make_unique<ValidateMeshStep>());
    Config.PerType.emplace_back(EAssetType::Scene, std::move(ScenePipeline));

    return Config;
}

Pipeline const* PipelineConfig::findFor(EAssetType Type) const noexcept
{
    for (auto const& [CandidateType, PipelineValue] : PerType) {
        if (CandidateType == Type) {
            return &PipelineValue;
        }
    }
    return nullptr;
}

// ============================ ImportService ==================================

ImportService::ImportService(ImportServiceConfig Config)
    : ServiceConfig(std::move(Config))
{
}

std::expected<ImportResult, ImportError>
ImportService::importBytes(ImportRequest const& Request, std::span<std::byte const> Bytes)
{
    ImportResult Result;

    // ① 限额 + 哈希
    if (Bytes.size() > ServiceConfig.Limits.MaxSourceBytes) {
        return std::unexpected(makeImportError(
            EImportErrorCode::LimitExceeded, EImportStage::None,
            "source exceeds MaxSourceBytes"));
    }
    uint64_t const SourceHash = hashBytes(Bytes);

    // ② 探测翻译器
    if (!ServiceConfig.Translators) {
        return std::unexpected(makeImportError(
            EImportErrorCode::NoTranslator, EImportStage::Probe,
            "no translator registry configured"));
    }
    std::span<std::byte const> const Head = Bytes.first(
        Bytes.size() < ProbeHeadBytes ? Bytes.size() : ProbeHeadBytes);
    ITranslator* const Translator = ServiceConfig.Translators->findFor(Request.Source, Head);
    if (!Translator) {
        return std::unexpected(makeImportError(
            EImportErrorCode::NoTranslator, EImportStage::Probe,
            "no translator for source: " + std::string(Request.Source.toString())));
    }
    Result.CompletedStage = EImportStage::Probe;

    // ③ 增量命中: 数据库记录 → 缓存键 → 缓存读
    uint64_t const SettingsHash = Request.Settings.contentHash();
    std::string const SourceText = std::string(Request.Source.toString());
    if (Request.UseCache && ServiceConfig.Database && ServiceConfig.Cache) {
        AssetRecord const* Record = ServiceConfig.Database->findBySource(SourceText);
        if (Record && Record->SourceHash == SourceHash
            && Record->SettingsHash == SettingsHash
            && Record->TranslatorId == Translator->translatorId()
            && Record->TranslatorVersion == Translator->version()) {
            Result.CacheKeyValue = Record->CacheKeyValue;
            auto Cached = ServiceConfig.Cache->load(Record->CacheKeyValue);
            if (Cached) {
                auto Unpacked = Asset::unpack(*Cached, Request.Source);
                if (Unpacked && Unpacked->type() == Record->Type) {   // 类型回查: 键碰撞防御
                    ++CacheHits;
                    Result.AssetValue = std::move(*Unpacked);
                    Result.CacheHit = true;
                    Result.CompletedStage = EImportStage::Commit;
                    Result.Diagnostics.push_back(
                        "cache hit: " + CacheKey{Record->CacheKeyValue}.hex()
                        + " (跳过翻译与管线)");
                    return Result;
                }
                Result.Diagnostics.push_back(
                    "cache entry invalid (type mismatch), 降级重导");
            } else {
                Result.Diagnostics.push_back("cache entry missing, 降级重导: "
                                             + Cached.error().Message);
            }
        }
    }

    // ④ 翻译
    if (Request.Stop.stop_requested()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::Cancelled, EImportStage::Translate, "cancelled before translate"));
    }
    TranslateContext TranslateCtx{Request.Settings, ServiceConfig.Limits, Request.Stop,
                                  Result.Diagnostics};
    auto Translated = Translator->translate(Request.Source, Bytes, TranslateCtx);
    if (!Translated) {
        return std::unexpected(std::move(Translated.error()));
    }
    ++Translates;
    Result.AssetValue = std::move(*Translated);
    Result.CompletedStage = EImportStage::Translate;

    // ⑤ 管线(按翻译产出的类别选择; 无管线 = 直通)
    Pipeline const* PipelineValue = ServiceConfig.Pipelines.findFor(Result.AssetValue.type());
    if (PipelineValue) {
        PipelineContext PipelineCtx{Request.Settings, ServiceConfig.Limits, Result.Diagnostics};
        auto StepResult = PipelineValue->run(Result.AssetValue, PipelineCtx);
        if (!StepResult) {
            return std::unexpected(std::move(StepResult.error()));
        }
        Result.CompletedStage = EImportStage::Pipeline;
    }

    // ⑥ 打包(成功路径: pack 失败即整体失败, 不落任何盘)
    auto Packed = Result.AssetValue.pack();
    if (!Packed) {
        return std::unexpected(makeImportError(
            EImportErrorCode::InvalidInput, EImportStage::Build,
            "pack failed: " + Packed.error()));
    }
    Result.CompletedStage = EImportStage::Build;

    // ⑦ 缓存键(此时类别/管线已知) + 缓存写 + 数据库记
    uint64_t const PipelineHash =
        PipelineValue ? PipelineValue->contentHash() : 0;
    CacheKey const Key = CacheKey::compute(
        SourceHash, Translator->translatorId(), Translator->version(),
        SettingsHash, PipelineHash);
    Result.CacheKeyValue = Key.Value;

    if (ServiceConfig.Cache) {
        auto Stored = ServiceConfig.Cache->store(Key.Value, *Packed,
                                           ServiceConfig.Limits.MaxCacheEntryBytes);
        if (!Stored) {
            return std::unexpected(std::move(Stored.error()));
        }
    }
    if (Request.SaveDatabase && ServiceConfig.Database) {
        AssetRecord Record;
        Record.Id = Result.AssetValue.id();
        Record.Source = SourceText;
        Record.SourceHash = SourceHash;
        Record.CacheKeyValue = Key.Value;
        Record.Type = Result.AssetValue.type();
        Record.TranslatorId = std::string(Translator->translatorId());
        Record.TranslatorVersion = Translator->version();
        Record.SettingsHash = SettingsHash;
        for (Url const& Dependency : Result.AssetValue.dependencies()) {
            Record.Dependencies.push_back(toDependencyText(Dependency));
        }
        Record.ImportedUnixSeconds = static_cast<uint64_t>(
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
        ServiceConfig.Database->put(std::move(Record));
    }
    Result.CompletedStage = EImportStage::Commit;
    return Result;
}

std::expected<ImportResult, ImportError>
ImportService::importFile(ImportRequest const& Request)
{
    std::string const Path(Request.Source.path());
    std::ifstream Stream(Path, std::ios::binary | std::ios::ate);
    if (!Stream) {
        return std::unexpected(makeImportError(
            EImportErrorCode::InvalidInput, EImportStage::None,
            "cannot open file: " + Path));
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected(makeImportError(
            EImportErrorCode::InvalidInput, EImportStage::None,
            "cannot size file: " + Path));
    }
    if (static_cast<size_t>(Size) > ServiceConfig.Limits.MaxSourceBytes) {
        return std::unexpected(makeImportError(
            EImportErrorCode::LimitExceeded, EImportStage::None,
            "source exceeds MaxSourceBytes"));
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char*>(Bytes.data()), Size)) {
        return std::unexpected(makeImportError(
            EImportErrorCode::InvalidInput, EImportStage::None,
            "read failed: " + Path));
    }
    return importBytes(Request, Bytes);
}

} // namespace infra::asset
