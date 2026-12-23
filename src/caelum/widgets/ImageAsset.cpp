// ImageAsset.cpp — 图片资产解析实现(路径候选 + 格式分派).

#include <caelum/widgets/ImageAsset.hpp>

#include <infra/asset/texture/ImageFile.hpp>
#include <infra/string/Transcode.hpp>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace caelum::ui {
namespace {

// 是否带路径分隔符或扩展名(决定"图标名"还是"路径"解释).
bool looksLikePath(std::string_view Value) noexcept
{
    return Value.find('/') != std::string_view::npos ||
           Value.find('\\') != std::string_view::npos ||
           Value.find('.') != std::string_view::npos;
}

// 拼出全部候选路径并尝试解码.
std::shared_ptr<Image> tryLoad(std::vector<std::string> const& Candidates,
                               infra::texture::ImageLoadOptions const& Options)
{
    for (std::string const& Path : Candidates)
    {
        auto Loaded = infra::texture::loadFromFile(Path, Options);
        if (!Loaded)
        {
            continue;
        }
        auto Out = std::make_shared<Image>(Loaded->Width, Loaded->Height);
        Out->copyFrom(Loaded->Pixels);
        return Out;
    }
    return nullptr;
}

} // namespace

std::shared_ptr<Image> loadImageAsset(std::string_view NameOrPath, uint32_t SvgRasterWidth)
{
    if (NameOrPath.empty())
    {
        return nullptr;
    }
    // 资产相对路径(icon 名补 .svg 扩展, 落到 svg 目录).
    std::string AssetPath;
    if (looksLikePath(NameOrPath))
    {
        AssetPath = std::string(NameOrPath);
    }
    else
    {
        AssetPath = "svg/" + std::string(NameOrPath) + ".svg";
    }
    // 候选: "assets/<path>" 前缀 + 运行目录回溯层级.
    std::vector<std::string> Candidates;
    static constexpr char const* Prefixes[] = {"", "../", "../../", "../../../", "../../../../"};
    for (char const* Prefix : Prefixes)
    {
        Candidates.push_back(std::string(Prefix) + "assets/" + AssetPath);
    }
    // 路径形态也先按原样试一次(可能是绝对路径或已在 assets 下).
    if (looksLikePath(NameOrPath))
    {
        Candidates.insert(Candidates.begin(), std::string(NameOrPath));
    }
    infra::texture::ImageLoadOptions Options;
    Options.SvgWidth = SvgRasterWidth;
    return tryLoad(Candidates, Options);
}

// 文本资产候选路径(与图片资产同规则).
std::vector<std::string> textCandidates(std::string_view NameOrPath)
{
    std::vector<std::string> Candidates;
    if (looksLikePath(NameOrPath))
    {
        Candidates.push_back(std::string(NameOrPath));
    }
    static constexpr char const* Prefixes[] = {"", "../", "../../", "../../../", "../../../../"};
    for (char const* Prefix : Prefixes)
    {
        Candidates.push_back(std::string(Prefix) + "assets/" + std::string(NameOrPath));
    }
    return Candidates;
}

std::string loadTextFileAsset(std::string_view NameOrPath, std::string const& Encoding,
                              std::string* OutEncoding)
{
    for (std::string const& Path : textCandidates(NameOrPath))
    {
        std::ifstream File(Path, std::ios::binary);
        if (!File)
        {
            continue;
        }
        std::ostringstream Buffer;
        Buffer << File.rdbuf();
        std::string Raw = Buffer.str();
        // BOM 优先; 否则按声明编码; 未支持编码降级 utf-8.
        std::string UsedEncoding = "utf-8";
        if (Raw.size() >= 3 && static_cast<uint8_t>(Raw[0]) == 0xEF &&
            static_cast<uint8_t>(Raw[1]) == 0xBB && static_cast<uint8_t>(Raw[2]) == 0xBF)
        {
            Raw.erase(0, 3);
            UsedEncoding = "utf-8";
        }
        else if (Raw.size() >= 2 && static_cast<uint8_t>(Raw[0]) == 0xFF &&
                 static_cast<uint8_t>(Raw[1]) == 0xFE)
        {
            Raw.erase(0, 2);
            UsedEncoding = "utf-16le";
        }
        else if (Raw.size() >= 2 && static_cast<uint8_t>(Raw[0]) == 0xFE &&
                 static_cast<uint8_t>(Raw[1]) == 0xFF)
        {
            Raw.erase(0, 2);
            UsedEncoding = "utf-16be";
        }
        else
        {
            UsedEncoding = Encoding;
        }
        if (UsedEncoding == "utf-16le" || UsedEncoding == "utf-16be")
        {
            bool const Little = UsedEncoding == "utf-16le";
            std::vector<char16_t> Units(Raw.size() / 2);
            for (size_t I = 0; I + 1 < Raw.size(); I += 2)
            {
                uint8_t const A = static_cast<uint8_t>(Raw[I]);
                uint8_t const B = static_cast<uint8_t>(Raw[I + 1]);
                Units[I / 2] = static_cast<char16_t>(Little ? (A | (B << 8)) : (B | (A << 8)));
            }
            if (OutEncoding) *OutEncoding = UsedEncoding;
            auto Converted = infra::unicode::doUTF16ToUTF8(
                infra::StringView16(Units.data(), Units.size()));
            return std::string(Converted.data(), Converted.size());
        }
        // utf-8(默认; gbk 等未支持编码按 utf-8 降级).
        if (OutEncoding) *OutEncoding = UsedEncoding;
        return Raw;
    }
    return {};
}

} // namespace caelum::ui
