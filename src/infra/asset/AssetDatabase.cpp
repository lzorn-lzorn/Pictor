// ============================================================================
// AssetDatabase.cpp — 资产注册表实现(JSON 持久化)
// ============================================================================
//
// 文件格式(规范):
//   { "schema": "pictor.assetdb/1", "records": [ { "id", "source",
//     "source_hash", "cache_key", "type", "translator", "translator_version",
//     "settings_hash", "dependencies": [...], "imported_unix" } ] }
// 读取对未知键宽容(前向兼容), 对缺失/类型错误显式拒绝; 保存为原子写。

#include <infra/asset/AssetDatabase.hpp>

#include <infra/serde/SerdeADT.hpp>
#include <infra/serde/SerdeJsonEngine.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace infra::asset {

namespace {

inline constexpr std::string_view SchemaName = "pictor.assetdb/1";

[[nodiscard]] ImportError dbError(std::string Message)
{
    return ImportError{ .Code = EImportErrorCode::DatabaseIoFailed, .Stage = EImportStage::Commit, .Message = std::move(Message) };
}

[[nodiscard]] std::expected<AssetRecord, ImportError> jsonToRecord(infra::SerdeADT const& Adt)
{
    AssetRecord Record;
    auto RequireString = [&](char const* Key, std::string& Out) -> std::expected<void, ImportError> {
        infra::SerdeADT const* Value = Adt.find(Key);
        if (!Value || !Value->isString()) {
            return std::unexpected(dbError(std::string("record: missing/typed field \"") + Key + "\""));
        }
        Out = Value->asString();
        return {};
    };
    auto RequireUint = [&](char const* Key, uint64_t& Out) -> std::expected<void, ImportError> {
        infra::SerdeADT const* Value = Adt.find(Key);
        if (!Value || !Value->isUint()) {
            return std::unexpected(dbError(std::string("record: missing/typed field \"") + Key + "\""));
        }
        Out = Value->asUint();
        return {};
    };

    std::string IdText;
    if (auto Result = RequireString("id", IdText); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    if (!infra::GId::parse(IdText, Record.Id) || !Record.Id.isValid()) {
        return std::unexpected(dbError("record: invalid id \"" + IdText + "\""));
    }
    if (auto Result = RequireString("source", Record.Source); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    if (auto Result = RequireUint("source_hash", Record.SourceHash); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    if (auto Result = RequireUint("cache_key", Record.CacheKeyValue); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    std::string TypeText;
    if (auto Result = RequireString("type", TypeText); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    Record.Type = EAssetType::Unknown;
    for (uint32_t Candidate = 0; Candidate < static_cast<uint32_t>(EAssetType::CustomBase); ++Candidate) {
        if (assetTypeName(static_cast<EAssetType>(Candidate)) == TypeText) {
            Record.Type = static_cast<EAssetType>(Candidate);
            break;
        }
    }
    if (auto Result = RequireString("translator", Record.TranslatorId); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    uint64_t TranslatorVersion = 0;
    if (auto Result = RequireUint("translator_version", TranslatorVersion); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    Record.TranslatorVersion = static_cast<uint32_t>(TranslatorVersion);
    if (auto Result = RequireUint("settings_hash", Record.SettingsHash); !Result) {
        return std::unexpected(std::move(Result.error()));
    }
    if (infra::SerdeADT const* Dependencies = Adt.find("dependencies")) {
        if (!Dependencies->isArray()) {
            return std::unexpected(dbError("record: dependencies must be an array"));
        }
        for (infra::SerdeADT const& Item : Dependencies->asArray()) {
            if (!Item.isString()) {
                return std::unexpected(dbError("record: dependency must be a string"));
            }
            Record.Dependencies.push_back(Item.asString());
        }
    }
    if (infra::SerdeADT const* Imported = Adt.find("imported_unix")) {
        if (Imported->isUint()) {
            Record.ImportedUnixSeconds = Imported->asUint();
        }
    }
    return Record;
}

} // namespace

std::expected<void, ImportError> AssetDatabase::load()
{
    Records.clear();
    if (PathValue.empty()) {
        return {};   // 仅内存态
    }
    std::ifstream Stream(PathValue, std::ios::binary);
    if (!Stream) {
        return {};   // 文件不存在 = 空库(首次启动); 不视为错误
    }
    std::string Text((std::istreambuf_iterator<char>(Stream)), std::istreambuf_iterator<char>());
    if (Text.empty()) {
        return {};
    }

    infra::SerdeADT Root;
    try {
        infra::SerdeJsonEngine Engine;
        Root = Engine.parse(Text);
    } catch (std::exception const& E) {
        return std::unexpected(dbError("load: JSON 解析失败: " + std::string(E.what())));
    }
    if (!Root.isObject()) {
        return std::unexpected(dbError("load: root must be an object"));
    }
    if (infra::SerdeADT const* Schema = Root.find("schema")) {
        if (!Schema->isString() || Schema->asString() != SchemaName) {
            return std::unexpected(dbError("load: unsupported schema"));
        }
    }
    infra::SerdeADT const* RecordsValue = Root.find("records");
    if (!RecordsValue || !RecordsValue->isArray()) {
        return std::unexpected(dbError("load: missing records array"));
    }
    for (infra::SerdeADT const& Item : RecordsValue->asArray()) {
        if (!Item.isObject()) {
            return std::unexpected(dbError("load: record must be an object"));
        }
        auto Record = jsonToRecord(Item);
        if (!Record) {
            return std::unexpected(std::move(Record.error()));
        }
        Records.push_back(std::move(*Record));
    }
    return {};
}

std::expected<void, ImportError> AssetDatabase::save() const
{
    if (PathValue.empty()) {
        return {};
    }
    infra::SerdeObject Root;
    Root.emplace_back("schema", std::string(SchemaName));
    infra::SerdeArray RecordsArray;
    for (AssetRecord const& Record : Records) {
        infra::SerdeObject Object;
        Object.emplace_back("id", Record.Id.toString());
        Object.emplace_back("source", Record.Source);
        Object.emplace_back("source_hash", Record.SourceHash);
        Object.emplace_back("cache_key", Record.CacheKeyValue);
        Object.emplace_back("type", std::string(assetTypeName(Record.Type)));
        Object.emplace_back("translator", Record.TranslatorId);
        Object.emplace_back("translator_version", Record.TranslatorVersion);
        Object.emplace_back("settings_hash", Record.SettingsHash);
        infra::SerdeArray Dependencies;
        for (std::string const& Dependency : Record.Dependencies) {
            Dependencies.emplace_back(Dependency);
        }
        Object.emplace_back("dependencies", std::move(Dependencies));
        Object.emplace_back("imported_unix", Record.ImportedUnixSeconds);
        RecordsArray.emplace_back(std::move(Object));
    }
    Root.emplace_back("records", std::move(RecordsArray));

    std::string Text;
    try {
        infra::SerdeJsonEngine Engine;
        Text = Engine.serialize(infra::SerdeADT(std::move(Root)));
    } catch (std::exception const& E) {
        return std::unexpected(dbError("save: 序列化失败: " + std::string(E.what())));
    }

    std::error_code ErrorCode;
    std::filesystem::path const FinalPath(PathValue);
    // 父目录自建(缺省 intermediate/ 层级可能不存在)
    if (std::filesystem::path const Parent = FinalPath.parent_path(); !Parent.empty()) {
        std::filesystem::create_directories(Parent, ErrorCode);
        if (ErrorCode) {
            return std::unexpected(dbError("save: cannot create directory "
                                           + Parent.string() + ": " + ErrorCode.message()));
        }
        ErrorCode.clear();
    }
    std::filesystem::path const TempPath = FinalPath.string() + ".tmp";
    {
        std::ofstream Stream(TempPath, std::ios::binary | std::ios::trunc);
        if (!Stream) {
            return std::unexpected(dbError("save: cannot create temp file"));
        }
        Stream << Text;
        Stream.flush();
        if (!Stream) {
            return std::unexpected(dbError("save: write failed"));
        }
    }
    std::filesystem::remove(FinalPath, ErrorCode);
    ErrorCode.clear();
    std::filesystem::rename(TempPath, FinalPath, ErrorCode);
    if (ErrorCode) {
        std::filesystem::remove(TempPath);
        return std::unexpected(dbError("save: rename failed: " + ErrorCode.message()));
    }
    return {};
}

void AssetDatabase::put(AssetRecord Record)
{
    // 覆盖语义(二选一命中): 同 Id(身份覆盖, 如编辑器改名)或同 (来源, 缓存键)
    // (重导同一产物覆盖, 防旧记录累积)。多产物导入共享来源但缓存键互异
    // (ProductIndex 入键), 故各产物记录并存; 同产物重导产生新 GId 也不
    // 会累积 —— 按缓存键命中旧记录直接覆盖。
    for (AssetRecord& Existing : Records) {
        if (Existing.Id == Record.Id
            || (Existing.Source == Record.Source
                && Existing.CacheKeyValue == Record.CacheKeyValue)) {
            Existing = std::move(Record);
            return;
        }
    }
    Records.push_back(std::move(Record));
}

AssetRecord const* AssetDatabase::findById(GId const& Id) const noexcept
{
    for (AssetRecord const& Record : Records) {
        if (Record.Id == Id) {
            return &Record;
        }
    }
    return nullptr;
}

AssetRecord const* AssetDatabase::findBySource(std::string_view Canonical) const noexcept
{
    for (AssetRecord const& Record : Records) {
        if (Record.Source == Canonical) {
            return &Record;
        }
    }
    return nullptr;
}

std::vector<AssetRecord const*> AssetDatabase::findDependents(std::string_view Canonical) const
{
    std::vector<AssetRecord const*> Out;
    for (AssetRecord const& Record : Records) {
        for (std::string const& Dependency : Record.Dependencies) {
            if (Dependency == Canonical) {
                Out.push_back(&Record);
                break;
            }
        }
    }
    return Out;
}

} // namespace infra::asset
