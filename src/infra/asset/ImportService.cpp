// ============================================================================
// ImportService.cpp — 导入编排实现
// ============================================================================

#include <infra/asset/ImportService.hpp>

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

/** @brief 规范化 Url 文本 -> 依赖记录字符串。 */
[[nodiscard]] std::string toDependencyText(infra::Url const& Dependency)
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
                           uint64_t PipelineHash, uint32_t ProductIndex)
{
    // 规范字节流: 'A' 'K' '1' 标签 -> 各分量小端 + 0xFF 分隔 -> FNV-1a64。
    // 分隔符避免相邻分量拼接歧义; 分量顺序固定即语义固定; 多产物以
    // ProductIndex 区分(0 = 主产物)。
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
    for (int Shift = 0; Shift < 32; Shift += 8) {
        Canonical.push_back(static_cast<uint8_t>((ProductIndex >> Shift) & 0xFFu));
    }
    return CacheKey{infra::hash::fnv1a64(Canonical.data(), Canonical.size())};
}

// ============================ ImportService ==================================

ImportService::ImportService(ImportServiceConfig Config)
    : ServiceConfig(std::move(Config))
{
}

std::expected<ImportResult, ImportError>
ImportService::importBytes(ImportRequest const& Request, std::span<std::byte const> Bytes)
{
    using namespace std::chrono;
    ImportResult Result;

    // 1. 限额 + 哈希
    if (Bytes.size() > ServiceConfig.Limits.MaxSourceBytes) {
        return std::unexpected(ImportError {
            .Code = EImportErrorCode::LimitExceeded,
            .Stage = EImportStage::None,
            .Message = "source exceeds MaxSourceBytes"
        });
    }
    uint64_t const SourceHash = hashBytes(Bytes);

    // 2. 探测翻译器
    if (!ServiceConfig.Translators) {
        return std::unexpected(ImportError{
            .Code = EImportErrorCode::NoTranslator,
            .Stage = EImportStage::Probe,
            .Message = "no translator registry configured"
        });
    }
    std::span<std::byte const> const Head = Bytes.first(Bytes.size() < ProbeHeadBytes ? Bytes.size() : ProbeHeadBytes);
    ITranslator* Translator = ServiceConfig.Translators->findFor(Request.Source, Head);
    if (!Translator) {
        return std::unexpected(ImportError{
            .Code = EImportErrorCode::NoTranslator,
            .Stage = EImportStage::Probe,
            .Message = "no translator for source: " + std::string(Request.Source.toString())
        });
    }
    Result.CompletedStage = EImportStage::Probe;

    // 3. 增量命中: 数据库记录 -> 缓存键 -> 缓存读
    uint64_t const SettingsHash = Request.Settings.contentHash();
    std::string const SourceText = std::string(Request.Source.toString());
    if (Request.UseCache && ServiceConfig.Database && ServiceConfig.Cache) {
        AssetRecord const* Record = ServiceConfig.Database->findBySource(SourceText);
        if (Record
            && Record->SourceHash == SourceHash
            && Record->SettingsHash == SettingsHash
            && Record->TranslatorId == Translator->getTranslatorId()
            && Record->TranslatorVersion == Translator->version()) {

            Result.CacheKeyValue = Record->CacheKeyValue;
            auto Cached = ServiceConfig.Cache->load(Record->CacheKeyValue);
            if (Cached) {
                auto Unpacked = Asset::unpack(*Cached, Request.Source);
                if (Unpacked && Unpacked->type() == Record->Type) {   // 类型回查: 键碰撞防御
                    ++CacheHits;
                    Result.AssetValue     = std::move(*Unpacked);
                    Result.CacheHit       = true;
                    Result.CompletedStage = EImportStage::Commit;
                    Result.Diagnostics.emplace_back(
                        "cache hit: "
                        + CacheKey{ Record->CacheKeyValue }.hex()
                        + " (跳过翻译与管线)");
                    Result.Diagnostics.emplace_back("cache hit: 附带产物不随缓存恢复(v1), 由调用方按需重导");
                    return Result;
                }
                Result.Diagnostics.emplace_back("cache entry invalid (type mismatch), 降级重导");
            } else {
                Result.Diagnostics.emplace_back("cache entry missing, 降级重导: " + Cached.error().Message);
            }
        }
    }

    // 4. 翻译
    if (Request.Stop.stop_requested()) {
        return std::unexpected(ImportError{
            .Code = EImportErrorCode::Cancelled,
            .Stage = EImportStage::Translate,
            .Message = "cancelled before translate"
        });
    }

    TranslateContext TranslateCtx{
        .Settings    = Request.Settings,
        .Limits      = ServiceConfig.Limits,
        .Stop        = Request.Stop,
        .Diagnostics = Result.Diagnostics
    };
    auto Translated = Translator->translate(Request.Source, Bytes, TranslateCtx);
    if (!Translated) {
        return std::unexpected(std::move(Translated.error()));
    }
    ++Translates;
    Result.AssetValue = std::move(*Translated);
    Result.CompletedStage = EImportStage::Translate;

    // 5. 管线(按翻译产出的类别选择; 无管线 = 直通); 步骤可经 PipelineContext::Products 发射附加产物(资产图的多产物导入)
    Pipeline const* PipelineValue = ServiceConfig.Pipelines.findFor(Result.AssetValue.type());
    if (PipelineValue) {
        PipelineContext PipelineCtx{
            .Settings    = Request.Settings,
            .Limits      = ServiceConfig.Limits,
            .Diagnostics = Result.Diagnostics,
            .Products    = &Result.ByProducts
        };
        auto StepResult = PipelineValue->run(Result.AssetValue, PipelineCtx);
        if (!StepResult) {
            return std::unexpected(std::move(StepResult.error()));
        }
        Result.CompletedStage = EImportStage::Pipeline;
    }
    uint64_t const PipelineHash = PipelineValue ? PipelineValue->contentHash() : 0;

    // 6.7. 提交(主产物 + 附带产物): 打包 -> 缓存写 -> 数据库记.
    std::vector<Asset const*> AllProducts;
    AllProducts.reserve(1 + Result.ByProducts.size());
    AllProducts.push_back(&Result.AssetValue);
    for (Asset const& ByProduct : Result.ByProducts) {
        AllProducts.push_back(&ByProduct);
    }
    uint32_t ProductIndex = 0;
    for (Asset const* Product : AllProducts) {
        auto Packed = Product->pack();
        if (!Packed) {
            return std::unexpected(ImportError{
                .Code = EImportErrorCode::InvalidInput,
                .Stage = EImportStage::Build,
                .Message = "pack failed: " + Packed.error()
            });
        }
        CacheKey const Key = CacheKey::compute(
            SourceHash,
            Translator->getTranslatorId(),
            Translator->version(),
            SettingsHash,
            PipelineHash,
            ProductIndex
        );
        if (ProductIndex == 0) {
            Result.CacheKeyValue = Key.Value;
        }
        if (ServiceConfig.Cache) {
            auto Stored = ServiceConfig.Cache->store(
                Key.Value,
                *Packed,
                 ServiceConfig.Limits.MaxCacheEntryBytes);
            if (!Stored) {
                return std::unexpected(std::move(Stored.error()));
            }
        }
        if (Request.SaveDatabase && ServiceConfig.Database) {
            AssetRecord Record;
            Record.Id = Product->id();
            Record.Source = SourceText;
            Record.SourceHash = SourceHash;
            Record.CacheKeyValue = Key.Value;
            Record.Type = Product->type();
            Record.TranslatorId = std::string(Translator->getTranslatorId());
            Record.TranslatorVersion = Translator->version();
            Record.SettingsHash = SettingsHash;
            for (AssetDependency const& Dependency : Product->dependencies()) {
                Record.Dependencies.push_back(toDependencyText(Dependency.UrlValue));
            }
            Record.ImportedUnixSeconds = static_cast<uint64_t>(system_clock::to_time_t(system_clock::now()));
            ServiceConfig.Database->put(std::move(Record));
        }
        ++ProductIndex;
    }
    // 数据库落盘(原子写): put 只改内存 —— 不落盘则每次进程启动数据库为空,
    // 缓存命中判定(findBySource)永远失败 -> 运行时每次启动全量重导入。
    // 在提交段末尾统一 save, 一次导入只写一次盘。
    if (Request.SaveDatabase && ServiceConfig.Database) {
        auto Saved = ServiceConfig.Database->save();
        if (!Saved) {
            return std::unexpected(std::move(Saved.error()));
        }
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
        return std::unexpected(ImportError{ .Code = EImportErrorCode::InvalidInput, .Stage = EImportStage::None, .Message = "cannot open file: " + Path });
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected(ImportError{ .Code = EImportErrorCode::InvalidInput, .Stage = EImportStage::None, .Message = "cannot size file: " + Path });
    }
    if (static_cast<size_t>(Size) > ServiceConfig.Limits.MaxSourceBytes) {
        return std::unexpected(ImportError{ .Code = EImportErrorCode::LimitExceeded, .Stage = EImportStage::None, .Message = "source exceeds MaxSourceBytes" });
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char*>(Bytes.data()), Size)) {
        return std::unexpected(ImportError{ .Code = EImportErrorCode::InvalidInput, .Stage = EImportStage::None, .Message = "read failed: " + Path });
    }
    return importBytes(Request, Bytes);
}

} // namespace infra::asset
