// ============================================================================
// CookerMain.cpp — 离线资产烘焙 CLI(无窗口依赖)
// ============================================================================
//
// [定位]
//   构建期批量工具: 遍历源目录, 经 ImportService(翻译 → 管线 → 多产物)
//   导入全部已知源格式, 产物统一落 .asset 文件。复用与引擎 AssetModule
//   相同的注册装配(纹理/音频/数据表/骨骼/网格/场景), 不链接渲染与窗口。
//
// [用法]
//   pictor-cooker <source-path> [--out <dir>] [--platform <tag>]
//
// [退出码] 0 = 全部成功(允许可恢复诊断); 1 = 存在致命导入失败。

#include <infra/asset/AssetDatabase.hpp>
#include <infra/asset/AssetManager.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/asset/audiocook/AudioAssetBinding.hpp>
#include <infra/asset/datatable/AssetBinding.hpp>
#include <infra/asset/skeleton/CharacterAsset.hpp>
#include <infra/asset/texture/AssetBinding.hpp>
#include <infra/asset/translators/MtlTranslator.hpp>
#include <infra/asset/translators/ObjTranslator.hpp>
#include <infra/asset/translators/PasTranslator.hpp>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace Fs = std::filesystem;

/** @brief 源扩展名白名单(翻译器会兜底拒绝未知格式)。 */
bool isCookableExtension(std::string_view Extension)
{
    static constexpr std::string_view Extensions[] = {
        ".obj", ".mtl", ".png", ".jpg", ".jpeg", ".bmp", ".webp", ".svg",
        ".wav", ".csv", ".xlsx", ".gltf", ".glb", ".ttf", ".otf", ".ktx2",
        ".ktx", ".dds", ".uid", ".ui", ".asset", ".pas",
    };
    for (std::string_view const Candidate : Extensions) {
        if (Extension == Candidate) {
            return true;
        }
    }
    return false;
}

} // namespace

int main(int Argc, char** Argv)
{
    std::vector<std::string_view> Args;
    for (int Index = 1; Index < Argc; ++Index) {
        Args.emplace_back(Argv[Index]);
    }
    if (Args.empty()) {
        std::printf("用法: pictor-cooker <source-path> [--out <dir>] [--platform <tag>]\n");
        return 1;
    }
    Fs::path const SourcePath(Args[0]);
    Fs::path OutDir("cooked");
    std::string Platform;
    for (size_t Index = 1; Index < Args.size(); ++Index) {
        if (Args[Index] == "--out" && Index + 1 < Args.size()) {
            OutDir = Fs::path(Args[Index + 1]);
            ++Index;
        } else if (Args[Index] == "--platform" && Index + 1 < Args.size()) {
            Platform = std::string(Args[Index + 1]);
            ++Index;
        }
    }

    // ---- 装配(与引擎 AssetModule 同构; 无 caelum/渲染) ----
    infra::asset::TranslatorRegistry Translators;
    Translators.add(std::make_unique<infra::asset::PasTranslator>());
    Translators.add(std::make_unique<infra::asset::ObjTranslator>());
    Translators.add(std::make_unique<infra::asset::MtlTranslator>());
    infra::texture::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    infra::audio::registerAudioAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    infra::datatable::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    infra::skeleton::registerSkeletonAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());

    infra::asset::AssetCache Cache;
    Cache.setDirectory("intermediate/cache/assets");
    infra::asset::AssetDatabase Database;
    Database.setPath("intermediate/assets.db.json");
    // 载入既有数据库(跨进程增量: 未变源文件直接缓存命中, 跳过翻译)
    [[maybe_unused]] auto Loaded = Database.load();
    infra::asset::ImportServiceConfig Config;
    Config.Translators = &Translators;
    Config.Cache = &Cache;
    Config.Database = &Database;
    Config.Pipelines = infra::asset::PipelineConfig::defaults();
    infra::asset::ImportService Importer(std::move(Config));

    Fs::create_directories(OutDir);
    size_t Total = 0;
    size_t Failed = 0;

    // ---- 遍历导入(递归; 源目录不存在即失败) ----
    if (!Fs::exists(SourcePath)) {
        std::printf("cooker: 源路径不存在: %s\n", SourcePath.string().c_str());
        return 1;
    }
    std::vector<Fs::path> Sources;
    if (Fs::is_directory(SourcePath)) {
        for (auto const& Entry : Fs::recursive_directory_iterator(SourcePath)) {
            if (Entry.is_regular_file()
                && isCookableExtension(Entry.path().extension().string())) {
                Sources.push_back(Entry.path());
            }
        }
    } else {
        Sources.push_back(SourcePath);
    }

    for (Fs::path const& Source : Sources) {
        infra::asset::ImportRequest Request;
        Request.Source = infra::Url::fromFile(Source.string());
        Request.Settings.Platform = Platform;
        auto Imported = Importer.importFile(Request);
        if (!Imported || !Imported->isOk()) {
            ++Failed;
            std::printf("[FAIL] %s: %s\n", Source.string().c_str(),
                        Imported ? Imported->Error.Message.c_str() : "unknown error");
            continue;
        }
        ++Total;
        // 主产物 + 附带产物各自落 .asset
        std::vector<infra::asset::Asset const*> Products{&Imported->AssetValue};
        for (infra::asset::Asset const& ByProduct : Imported->ByProducts) {
            Products.push_back(&ByProduct);
        }
        size_t ProductIndex = 0;
        for (infra::asset::Asset const* Product : Products) {
            std::string const FileName =
                Source.stem().string()
                + (ProductIndex == 0 ? "" : "_p" + std::to_string(ProductIndex))
                + ".asset";
            Fs::path const OutFile = OutDir / FileName;
            auto Packed = Product->pack();
            if (!Packed) {
                ++Failed;
                std::printf("[FAIL] %s: pack: %s\n", Source.string().c_str(),
                            Packed.error().c_str());
                continue;
            }
            FILE* File = nullptr;
#ifdef _MSC_VER
            if (fopen_s(&File, OutFile.string().c_str(), "wb") != 0 || !File) {
#else
            File = std::fopen(OutFile.string().c_str(), "wb");
            if (!File) {
#endif
                ++Failed;
                std::printf("[FAIL] %s: 无法写出 %s\n", Source.string().c_str(),
                            OutFile.string().c_str());
                continue;
            }
            fwrite(Packed->data(), 1, Packed->size(), File);
            fclose(File);
            ++ProductIndex;
        }
        std::printf("[OK]   %s (%zu 产物)\n", Source.string().c_str(), ProductIndex);
        for (std::string const& Diagnostic : Imported->Diagnostics) {
            std::printf("         %s\n", Diagnostic.c_str());
        }
    }

    std::printf("cooker: %zu 成功, %zu 失败, 产物目录 %s\n", Total, Failed,
                OutDir.string().c_str());
    return Failed == 0 ? 0 : 1;
}
