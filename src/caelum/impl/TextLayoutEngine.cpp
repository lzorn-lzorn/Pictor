// TextLayoutEngine.cpp — 惰性重建 + 测量/绘制 + 未初始化降级度量.

#include <caelum/TextLayoutEngine.hpp>

#include <caelum/Error.hpp>
#include <caelum/PaintContext.hpp>

#include <infra/string/Transcode.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

namespace caelum::ui {

TextLayoutEngine::TextLayoutEngine(FontHandle Font, std::vector<FontHandle> Fallbacks)
    : Font(Font), Fallbacks(std::move(Fallbacks))
{
}

void TextLayoutEngine::setText(std::string_view Value)
{
    Text.assign(Value);
    Dirty = true;
}

void TextLayoutEngine::setFont(FontHandle Value)
{
    Font = Value;
    Dirty = true;
}

void TextLayoutEngine::setFallbackFonts(std::vector<FontHandle> Value)
{
    Fallbacks = std::move(Value);
    Dirty = true;
}

void TextLayoutEngine::setFontSize(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("Font size must be finite and positive");
    }
    FontSize = Value;
    Dirty = true;
}

void TextLayoutEngine::setPixelScale(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("Pixel scale must be finite and positive");
    }
    PixelScale = Value;
    Dirty = true;
}

void TextLayoutEngine::setMaxWidth(float Value)
{
    if (!std::isfinite(Value) || Value < 0)
    {
        throwInvalidArgument("Max width must be finite and nonnegative");
    }
    MaxWidth = Value;
    Dirty = true;
}

void TextLayoutEngine::setColor(Color Value)
{
    if (!std::isfinite(Value.r()) || !std::isfinite(Value.g()) || !std::isfinite(Value.b()) ||
        !std::isfinite(Value.a()))
    {
        throwInvalidArgument("Text color must be finite");
    }
    Tint = Value;
}

void TextLayoutEngine::setEnableOuterRender(bool Value)
{
    EnableOuterRender = Value;
}

std::string const& TextLayoutEngine::text() const noexcept
{
    return Text;
}

FontHandle TextLayoutEngine::font() const noexcept
{
    return Font;
}

float TextLayoutEngine::fontSize() const noexcept
{
    return FontSize;
}

float TextLayoutEngine::pixelScale() const noexcept
{
    return PixelScale;
}

float TextLayoutEngine::maxWidth() const noexcept
{
    return MaxWidth;
}

Color TextLayoutEngine::color() const noexcept
{
    return Tint;
}

bool TextLayoutEngine::isEnableOuterRender() const noexcept
{
    return EnableOuterRender;
}

void TextLayoutEngine::rebuildIfNeeded() const
{
    if (!Dirty)
    {
        return;
    }
    Dirty = false;
    FontService& Service = FontService::self();
    if (!Service.isInitialized())
    {
        FallbackMeasure = true;   // 服务未注入: 无字形, 度量走等宽近似
        return;
    }
    FallbackMeasure = false;
    if (Font.Value == 0)
    {
        Font = Service.defaultFont();   // 惰性取当前默认字体(支持晚初始化)
    }
    if (Font.Value == 0)
    {
        throwLogicError("Text service has no default font");
    }
    Service.setFallbackFonts(Font, Fallbacks);
    infra::unicode::EConvResult Result = infra::unicode::EConvResult::Ok;
    infra::BasicString<char32_t> const UTF32 = infra::unicode::doUTF8ToUTF32(
        infra::StringView{Text.data(), Text.size()}, infra::unicode::EOnInvalid::Strict, &Result);
    if (Result != infra::unicode::EConvResult::Ok)
    {
        throwInvalidArgument("Invalid UTF-8 text");
    }
    Layout = Service.createTextLayout(Font, std::u32string_view{UTF32.data(), UTF32.size()},
                                      FontSize, PixelScale, MaxWidth);
}

Vec2f TextLayoutEngine::measure() const
{
    rebuildIfNeeded();
    if (FallbackMeasure)
    {
        // 降级度量: 等宽近似(仅 headless/未注入时使用; 服务注入后不再走此路径).
        float const CharWidth = FontSize * 0.55f;
        uint32_t Lines = 1;
        size_t CharsPerLine = size_t(-1);
        if (MaxWidth > 0)
        {
            CharsPerLine = std::max<size_t>(1, static_cast<size_t>(MaxWidth / CharWidth));
        }
        size_t CodePoints = 0;
        for (char C : Text)
        {
            if ((static_cast<unsigned char>(C) & 0xC0) != 0x80)
            {
                ++CodePoints;
            }
        }
        if (CharsPerLine != size_t(-1) && CodePoints > CharsPerLine)
        {
            Lines = static_cast<uint32_t>((CodePoints + CharsPerLine - 1) / CharsPerLine);
        }
        float const LineWidth = std::min<float>(static_cast<float>(CodePoints) * CharWidth,
                                                MaxWidth > 0 ? MaxWidth : 1e9f);
        return {LineWidth, FontSize * 1.2f * static_cast<float>(Lines)};
    }
    return {Layout.Metrics.Width, Layout.Metrics.Height};
}

void TextLayoutEngine::paint(PaintContext& Context) const
{
    rebuildIfNeeded();
    if (FallbackMeasure)
    {
        return;   // 降级服务无字形(仅度量), 绘制为空
    }
    Context.drawTextLayout(Layout, {0, 0}, Tint);
}

} // namespace caelum::ui
