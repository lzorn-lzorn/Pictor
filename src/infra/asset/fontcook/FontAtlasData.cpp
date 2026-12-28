// ============================================================================
// FontAtlasData.cpp — 字体图集负载序列化实现
// ============================================================================
//
// 实现要点:
//   * 二进制 ADT 经 infra::getEngineFor(ESerdeBackend::Binary), 字段序固定 →
//     同负载恒产出同字节(确定性资产内容身份的基础);
//   * 序列化前全量校验(尺寸上限/像素长度/字形区域/数值有限), 反序列化时
//     逐字段判型 + 界内校验, 任意输入不崩溃;
//   * 尺寸上限 16384(2^14) 与 cooktexture 图集上限 32768 同量级, 覆盖 4K
//     图集并留裕量; 字形数上限 0x110000(全部 Unicode 码点空间)。

#include <infra/asset/fontcook/FontAtlasData.hpp>

#include <infra/serde/SerdeEngineFactory.hpp>

#include <cmath>
#include <cstring>
#include <string_view>
#include <utility>

namespace infra::fontcook {

namespace {

constexpr uint64_t MaxDimension = 16384;      // 图集单边上限
constexpr uint64_t MaxGlyphCount = 0x110000;  // Unicode 码点空间上限
constexpr uint32_t MaxCodepoint = 0x10FFFF;

/** @brief 从对象 ADT 读非负整数字段(int/uint 均接受)。 */
[[nodiscard]] std::expected<uint64_t, std::string>
readAdtUint(SerdeADT const& Value, std::string_view FieldName)
{
    if (Value.isUint()) {
        return Value.asUint();
    }
    if (Value.isInt()) {
        int64_t const Signed = Value.asInt();
        if (Signed < 0) {
            return std::unexpected("fontcook: field '" + std::string(FieldName)
                                   + "' must be non-negative");
        }
        return static_cast<uint64_t>(Signed);
    }
    return std::unexpected("fontcook: field '" + std::string(FieldName)
                           + "' must be an integer");
}

/** @brief 校验负载不变量; 失败返回诊断。 */
[[nodiscard]] std::expected<void, std::string> validateAtlas(FontAtlasData const& Atlas)
{
    if (Atlas.Mode != EGlyphRenderMode::Normal && Atlas.Mode != EGlyphRenderMode::Sdf) {
        return std::unexpected("fontcook: invalid render mode");
    }
    if (Atlas.PixelSize == 0 || Atlas.PixelSize > MaxDimension) {
        return std::unexpected("fontcook: pixel size out of range");
    }
    if (Atlas.Width == 0 || Atlas.Height == 0
        || Atlas.Width > MaxDimension || Atlas.Height > MaxDimension) {
        return std::unexpected("fontcook: atlas dimensions out of range");
    }
    if (Atlas.Rgba.size() != static_cast<uint64_t>(Atlas.Width) * Atlas.Height * 4) {
        return std::unexpected("fontcook: rgba size mismatch");
    }
    if (Atlas.Glyphs.size() > MaxGlyphCount) {
        return std::unexpected("fontcook: glyph count out of range");
    }
    for (GlyphEntry const& Entry : Atlas.Glyphs) {
        if (Entry.Codepoint > MaxCodepoint) {
            return std::unexpected("fontcook: glyph codepoint out of range");
        }
        if (static_cast<uint64_t>(Entry.AtlasX) + Entry.AtlasWidth > Atlas.Width
            || static_cast<uint64_t>(Entry.AtlasY) + Entry.AtlasHeight > Atlas.Height) {
            return std::unexpected("fontcook: glyph region out of atlas bounds");
        }
        if (!std::isfinite(Entry.AdvanceX) || !std::isfinite(Entry.BearingX)
            || !std::isfinite(Entry.BearingY)) {
            return std::unexpected("fontcook: glyph metrics must be finite");
        }
    }
    return {};
}

} // namespace

// ========================= 序列化 =========================

std::expected<std::vector<std::byte>, std::string>
serializeFontAtlas(FontAtlasData const& Atlas)
{
    std::expected<void, std::string> Valid = validateAtlas(Atlas);
    if (!Valid) {
        return std::unexpected(std::move(Valid.error()));
    }

    SerdeArray GlyphArray;
    GlyphArray.reserve(Atlas.Glyphs.size());
    for (GlyphEntry const& Entry : Atlas.Glyphs) {
        SerdeObject GlyphObject;
        GlyphObject.emplace_back("codepoint", SerdeADT{static_cast<uint64_t>(Entry.Codepoint)});
        GlyphObject.emplace_back("atlasX", SerdeADT{static_cast<uint64_t>(Entry.AtlasX)});
        GlyphObject.emplace_back("atlasY", SerdeADT{static_cast<uint64_t>(Entry.AtlasY)});
        GlyphObject.emplace_back("atlasWidth", SerdeADT{static_cast<uint64_t>(Entry.AtlasWidth)});
        GlyphObject.emplace_back("atlasHeight", SerdeADT{static_cast<uint64_t>(Entry.AtlasHeight)});
        GlyphObject.emplace_back("advanceX", SerdeADT{static_cast<double>(Entry.AdvanceX)});
        GlyphObject.emplace_back("bearingX", SerdeADT{static_cast<double>(Entry.BearingX)});
        GlyphObject.emplace_back("bearingY", SerdeADT{static_cast<double>(Entry.BearingY)});
        GlyphArray.emplace_back(SerdeADT{std::move(GlyphObject)});
    }

    SerdeBinary RgbaBytes(Atlas.Rgba.size());
    std::memcpy(RgbaBytes.data(), Atlas.Rgba.data(), Atlas.Rgba.size());

    SerdeObject Object;
    Object.emplace_back("fontName", SerdeADT{Atlas.FontName});
    Object.emplace_back("pixelSize", SerdeADT{static_cast<uint64_t>(Atlas.PixelSize)});
    Object.emplace_back("mode",
                        SerdeADT{static_cast<uint64_t>(
                            Atlas.Mode == EGlyphRenderMode::Sdf ? 1u : 0u)});
    Object.emplace_back("width", SerdeADT{static_cast<uint64_t>(Atlas.Width)});
    Object.emplace_back("height", SerdeADT{static_cast<uint64_t>(Atlas.Height)});
    Object.emplace_back("rgba", SerdeADT{std::move(RgbaBytes)});
    Object.emplace_back("glyphs", SerdeADT{std::move(GlyphArray)});
    SerdeADT Adt{std::move(Object)};

    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("fontcook: binary serde backend unavailable");
    }
    return Engine->serializeBytes(Adt);
}

// ========================= 反序列化 =========================

std::expected<FontAtlasData, std::string>
deserializeFontAtlas(std::span<std::byte const> Bytes)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("fontcook: binary serde backend unavailable");
    }
    std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected(std::move(Parsed.error()));
    }
    auto const* ObjectPtr = Parsed->tryAs<std::unique_ptr<SerdeObject>>();
    if (ObjectPtr == nullptr || *ObjectPtr == nullptr) {
        return std::unexpected("fontcook: deserializeFontAtlas: expected object");
    }
    SerdeObject const& Object = **ObjectPtr;

    std::string const* FontName = nullptr;
    uint64_t PixelSize = 0;
    uint64_t Mode = 0;
    uint64_t Width = 0;
    uint64_t Height = 0;
    SerdeBinary const* Rgba = nullptr;
    SerdeArray const* Glyphs = nullptr;
    for (auto const& [Key, Value] : Object) {
        if (Key == "fontName") {
            FontName = Value.tryAs<std::string>();
            if (FontName == nullptr) {
                return std::unexpected("fontcook: field 'fontName' must be string");
            }
        }
        else if (Key == "pixelSize" || Key == "mode" || Key == "width" || Key == "height") {
            std::expected<uint64_t, std::string> Read = readAdtUint(Value, Key);
            if (!Read) {
                return std::unexpected(std::move(Read.error()));
            }
            if (Key == "pixelSize") { PixelSize = *Read; }
            else if (Key == "mode") { Mode = *Read; }
            else if (Key == "width") { Width = *Read; }
            else { Height = *Read; }
        }
        else if (Key == "rgba") {
            Rgba = Value.tryAs<SerdeBinary>();
            if (Rgba == nullptr) {
                return std::unexpected("fontcook: field 'rgba' must be binary");
            }
        }
        else if (Key == "glyphs") {
            auto const* GlyphsPtr = Value.tryAs<std::unique_ptr<SerdeArray>>();
            if (GlyphsPtr == nullptr || *GlyphsPtr == nullptr) {
                return std::unexpected("fontcook: field 'glyphs' must be array");
            }
            Glyphs = (*GlyphsPtr).get();
        }
    }
    if (FontName == nullptr || Rgba == nullptr || Glyphs == nullptr) {
        return std::unexpected("fontcook: missing field 'fontName'/'rgba'/'glyphs'");
    }
    if (PixelSize == 0 || PixelSize > MaxDimension) {
        return std::unexpected("fontcook: pixel size out of range");
    }
    if (Mode > 1) {
        return std::unexpected("fontcook: render mode out of range");
    }
    if (Width == 0 || Height == 0 || Width > MaxDimension || Height > MaxDimension) {
        return std::unexpected("fontcook: atlas dimensions out of range");
    }
    if (Rgba->size() != Width * Height * 4) {
        return std::unexpected("fontcook: rgba size mismatch");
    }
    if (Glyphs->size() > MaxGlyphCount) {
        return std::unexpected("fontcook: glyph count out of range");
    }

    FontAtlasData Out;
    Out.FontName = *FontName;
    Out.PixelSize = static_cast<uint32_t>(PixelSize);
    Out.Mode = (Mode == 0) ? EGlyphRenderMode::Normal : EGlyphRenderMode::Sdf;
    Out.Width = static_cast<uint32_t>(Width);
    Out.Height = static_cast<uint32_t>(Height);
    Out.Rgba.resize(Rgba->size());
    std::memcpy(Out.Rgba.data(), Rgba->data(), Rgba->size());

    Out.Glyphs.reserve(Glyphs->size());
    for (SerdeADT const& GlyphValue : *Glyphs) {
        auto const* GlyphPtr = GlyphValue.tryAs<std::unique_ptr<SerdeObject>>();
        if (GlyphPtr == nullptr || *GlyphPtr == nullptr) {
            return std::unexpected("fontcook: glyph must be object");
        }
        SerdeObject const& GlyphObject = **GlyphPtr;
        GlyphEntry Entry;
        bool HasCodepoint = false, HasX = false, HasY = false, HasW = false, HasH = false;
        bool HasAdvance = false, HasBearingX = false, HasBearingY = false;
        for (auto const& [Key, Value] : GlyphObject) {
            if (Key == "codepoint" || Key == "atlasX" || Key == "atlasY"
                || Key == "atlasWidth" || Key == "atlasHeight") {
                std::expected<uint64_t, std::string> Read = readAdtUint(Value, Key);
                if (!Read) {
                    return std::unexpected(std::move(Read.error()));
                }
                if (*Read > 0xFFFF'FFFFull) { // 拒绝 uint32 溢出(防窄化回绕)
                    return std::unexpected("fontcook: glyph field '" + Key
                                           + "' out of range");
                }
                if (Key == "codepoint") { Entry.Codepoint = static_cast<uint32_t>(*Read); HasCodepoint = true; }
                else if (Key == "atlasX") { Entry.AtlasX = static_cast<uint32_t>(*Read); HasX = true; }
                else if (Key == "atlasY") { Entry.AtlasY = static_cast<uint32_t>(*Read); HasY = true; }
                else if (Key == "atlasWidth") { Entry.AtlasWidth = static_cast<uint32_t>(*Read); HasW = true; }
                else { Entry.AtlasHeight = static_cast<uint32_t>(*Read); HasH = true; }
            }
            else if (Key == "advanceX" || Key == "bearingX" || Key == "bearingY") {
                double const* Number = Value.tryAs<double>();
                if (Number == nullptr || !std::isfinite(*Number)) {
                    return std::unexpected("fontcook: glyph field '" + Key
                                           + "' must be a finite number");
                }
                if (Key == "advanceX") { Entry.AdvanceX = static_cast<float>(*Number); HasAdvance = true; }
                else if (Key == "bearingX") { Entry.BearingX = static_cast<float>(*Number); HasBearingX = true; }
                else { Entry.BearingY = static_cast<float>(*Number); HasBearingY = true; }
            }
        }
        if (!HasCodepoint || !HasX || !HasY || !HasW || !HasH
            || !HasAdvance || !HasBearingX || !HasBearingY) {
            return std::unexpected("fontcook: glyph missing field");
        }
        if (Entry.Codepoint > MaxCodepoint) {
            return std::unexpected("fontcook: glyph codepoint out of range");
        }
        if (static_cast<uint64_t>(Entry.AtlasX) + Entry.AtlasWidth > Width
            || static_cast<uint64_t>(Entry.AtlasY) + Entry.AtlasHeight > Height) {
            return std::unexpected("fontcook: glyph region out of atlas bounds");
        }
        Out.Glyphs.push_back(Entry);
    }
    return Out;
}

} // namespace infra::fontcook
