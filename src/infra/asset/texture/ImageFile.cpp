// ImageFile.cpp — 多格式图片解码(RGBA8 输出).
//
// 格式分派(按魔数自识别, 失败再按内容嗅探):
//   * WEBP: "RIFF....WEBP" → vendored libwebp(WebPDecodeRGBA);
//   * SVG:  文本含 "<svg"(大小写不敏感)→ vendored lunasvg;
//   * 其余(JPEG/PNG/BMP/GIF/...): vendored stb_image.
// 解码库均为私有依赖: 头文件不出公共头(与 PlatformFont/freetype 同模式).

#include <infra/asset/texture/ImageFile.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_FAILURE_USERMSG
#include <stb/stb_image.h>

#include <webp/decode.h>

#include <lunasvg.h>

#include <fstream>
#include <iterator>

namespace infra::texture{
namespace{
// 前缀嗅探: 数据是否以指定字节序列开头.
bool startsWith(std::span<uint8_t const> Bytes, std::string_view Magic) noexcept {
    return Bytes.size() >= Magic.size() &&
           std::memcmp(Bytes.data(), Magic.data(), Magic.size()) == 0;
}

// 内容嗅探: 数据(按文本解释)是否含指定子串(大小写不敏感).
bool containsAsciiCaseInsensitive(std::span<uint8_t const> Bytes, std::string_view Needle) noexcept {
    if (Bytes.size() < Needle.size() || Needle.empty()) {
        return false;
    }
    auto fold = [](char C) -> char {
        return C >= 'A' && C <= 'Z' ? static_cast<char>(C + ('a' - 'A')) : C;
    };
    for (size_t I = 0; I + Needle.size() <= Bytes.size(); ++I) {
        bool Match = true;
        for (size_t J = 0; J < Needle.size(); ++J) {
            if (fold(static_cast<char>(Bytes[I + J])) != fold(Needle[J])) {
                Match = false;
                break;
            }
        }
        if (Match) {
            return true;
        }
    }
    return false;
}

// ---- WEBP ----

std::expected<ImageFile, std::string> decodeWebp(std::span<uint8_t const> Bytes) {
    int Width  = 0;
    int Height = 0;
    if (WebPGetInfo(Bytes.data(), Bytes.size(), &Width, &Height) == 0) {
        return std::unexpected("webp: 头部解析失败");
    }
    if (Width <= 0 || Height <= 0) {
        return std::unexpected("webp: 尺寸非法");
    }
    uint8_t* Decoded = WebPDecodeRGBA(Bytes.data(), Bytes.size(), &Width, &Height);
    if (!Decoded) {
        return std::unexpected("webp: 解码失败");
    }
    ImageFile Out;
    Out.Width          = static_cast<uint32_t>(Width);
    Out.Height         = static_cast<uint32_t>(Height);
    size_t const Count = static_cast<size_t>(Width) * Height * 4;
    Out.Pixels.assign(Decoded, Decoded + Count);
    WebPFree(Decoded);
    return Out;
}

// ---- SVG(lunasvg) ----

std::expected<ImageFile, std::string> decodeSvg(std::span<uint8_t const> Bytes,
                                                ImageLoadOptions const & Options) {
    std::unique_ptr<lunasvg::Document> Document =
        lunasvg::Document::loadFromData(reinterpret_cast<char const *>(Bytes.data()), Bytes.size());
    if (!Document) {
        return std::unexpected("svg: 文档解析失败");
    }
    uint32_t TargetWidth  = Options.SvgWidth;
    uint32_t TargetHeight = Options.SvgHeight;
    if (TargetWidth == 0 && TargetHeight == 0) {
        // 固有尺寸(文档声明; 缺失时为 0 → 回退 256).
        TargetWidth  = static_cast<uint32_t>(std::max(0.0f, Document->width()));
        TargetHeight = static_cast<uint32_t>(std::max(0.0f, Document->height()));
    }
    if (TargetWidth == 0 && TargetHeight == 0) {
        TargetWidth  = 256;
        TargetHeight = 256;
    }
    else if (TargetWidth == 0) {
        float const Ratio = Document->height() > 0 ? Document->width() / Document->height() : 1.0f;
        TargetWidth       = static_cast<uint32_t>(static_cast<float>(TargetHeight) * Ratio);
    }
    else if (TargetHeight == 0) {
        float const Ratio = Document->width() > 0 ? Document->height() / Document->width() : 1.0f;
        TargetHeight      = static_cast<uint32_t>(static_cast<float>(TargetWidth) * Ratio);
    }
    if (TargetWidth == 0 || TargetHeight == 0) {
        return std::unexpected("svg: 光栅化尺寸非法");
    }
    lunasvg::Bitmap Bitmap = Document->renderToBitmap(
                                                      static_cast<int>(TargetWidth),
                                                      static_cast<int>(TargetHeight),
                                                      0x00000000);
    Bitmap.convertToRGBA();
    if (!Bitmap.valid() || !Bitmap.data()) {
        return std::unexpected("svg: 光栅化失败");
    }
    ImageFile Out;
    Out.Width          = static_cast<uint32_t>(Bitmap.width());
    Out.Height         = static_cast<uint32_t>(Bitmap.height());
    size_t const Count = static_cast<size_t>(Bitmap.width()) * Bitmap.height() * 4;
    Out.Pixels.assign(Bitmap.data(), Bitmap.data() + Count);
    return Out;
}

// ---- stb_image(JPEG/PNG/BMP/GIF/...) ----

std::expected<ImageFile, std::string> decodeStb(std::span<uint8_t const> Bytes) {
    int      Width = 0, Height = 0, Channels = 0;
    stbi_uc* Data  = stbi_load_from_memory(Bytes.data(),
                                           static_cast<int>(Bytes.size()),
                                           &Width,
                                           &Height,
                                           &Channels,
                                           4);
    if (!Data) {
        char const* const Reason = stbi_failure_reason();
        return std::unexpected(Reason ? Reason : "未知解码错误");
    }
    ImageFile Out;
    Out.Width          = static_cast<uint32_t>(Width);
    Out.Height         = static_cast<uint32_t>(Height);
    size_t const Count = static_cast<size_t>(Width) * Height * 4;
    Out.Pixels.assign(Data, Data + Count);
    stbi_image_free(Data);
    return Out;
}
} // namespace

std::expected<ImageFile, std::string> loadFromMemory(std::span<uint8_t const> Bytes,
                                                     ImageLoadOptions const & Options) {
    if (Bytes.empty()) {
        return std::unexpected("空数据");
    }
    if (startsWith(Bytes, "RIFF") && containsAsciiCaseInsensitive(Bytes.first(16), "WEBP")) {
        return decodeWebp(Bytes);
    }
    if (containsAsciiCaseInsensitive(Bytes.first(std::min<size_t>(Bytes.size(), 2048)), "<svg") ||
        containsAsciiCaseInsensitive(Bytes.first(std::min<size_t>(Bytes.size(), 512)), "<?xml")) {
        return decodeSvg(Bytes, Options);
    }
    return decodeStb(Bytes);
}

std::expected<ImageFile, std::string> loadFromFile(std::string_view        Path,
                                                   ImageLoadOptions const &Options) {
    std::ifstream File(std::string(Path), std::ios::binary);
    if (!File) {
        return std::unexpected("无法打开文件: " + std::string(Path));
    }
    std::vector<uint8_t> Bytes((std::istreambuf_iterator<char>(File)),
                               std::istreambuf_iterator<char>());
    if (Bytes.empty()) {
        return std::unexpected("空文件: " + std::string(Path));
    }
    return loadFromMemory(Bytes, Options);
}
} // namespace infra::texture
