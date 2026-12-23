// TextWidget.cpp — 文本控件: 描述变更 → 引擎惰性重建 + 失效传播.

#include <caelum/widgets/TextWidget.hpp>

#include <caelum/Error.hpp>
#include <caelum/PaintContext.hpp>
#include <infra/string/Transcode.hpp>

#include <cmath>
#include <utility>
#include <vector>

namespace caelum::ui {

TextWidget::TextWidget() : Engine(FontService::self().createTextLayoutEngine())
{
}

void TextWidget::setupTextLayoutEngine(TextLayoutEngine&) const
{
    // 默认: 引擎已由 FontService 用全局默认字体/回退初始化, 无需额外设置.
}

void TextWidget::ensureConfigured() const
{
    if (IsConfigured)
    {
        return;
    }
    setupTextLayoutEngine(*Engine);
    // 创建控件时服务尚未初始化、字体路径留待初始化后加载的情况.
    FontService& Service = FontService::self();
    if (Engine->font().Value == 0 && !FontPath.empty() && Service.isInitialized())
    {
        Engine->setFont(Service.loadFont(FontPath));
    }
    IsConfigured = true;
}

void TextWidget::setText(std::string Value)
{
    FullText = Value;   // 省略号截断的还原源
    EllipsisWidth = -1.0f;
    Engine->setText(std::move(Value));
    invalidate(EInvalidationReason::IVisual);
}

void TextWidget::setFontPath(std::string Value)
{
    if (FontPath == Value)
    {
        return;
    }
    FontPath = std::move(Value);
    FontService& Service = FontService::self();
    if (Service.isInitialized() && !FontPath.empty())
    {
        Engine->setFont(Service.loadFont(FontPath));   // 立即生效(失败向上抛, 与 __ui 一致)
    }
    else
    {
        Engine->setFont(FontHandle{});   // 服务未初始化: 待 ensureConfigured 加载
    }
    invalidate(EInvalidationReason::IVisual);
}

void TextWidget::setColor(Color Value)
{
    Engine->setColor(Value);
    invalidate(EInvalidationReason::Paint);
}

void TextWidget::setFontSize(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("Font size must be finite and positive");
    }
    Engine->setFontSize(Value);
    invalidate(EInvalidationReason::IVisual);
}

void TextWidget::setFontWeight(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("Font weight must be finite and positive");
    }
    FontWeight = Value;
    // 当前排版引擎按系统回退链选择字体, 字重字段先存储(供后续字形选择接入);
    // 值变化仍触发重绘以保持字段一致语义.
    invalidate(EInvalidationReason::Paint);
}

void TextWidget::setPixelScale(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("Pixel scale must be finite and positive");
    }
    PixelScaleExplicit = true;
    Engine->setPixelScale(Value);
    invalidate(EInvalidationReason::IVisual);
}

void TextWidget::syncPixelScale() const
{
    // 高 DPI: 字形按 字号*DpiScale 栅格化(位置仍按逻辑点), 1 逻辑点 = DpiScale 像素.
    if (PixelScaleExplicit)
    {
        return;
    }
    const float Dpi = effectiveDpiScale() > 0.0f ? effectiveDpiScale() : 1.0f;
    if (Engine->pixelScale() != Dpi)
    {
        Engine->setPixelScale(Dpi);
    }
}

void TextWidget::setMaxWidth(float Value)
{
    if (!std::isfinite(Value) || Value < 0)
    {
        throwInvalidArgument("Max width must be finite and nonnegative");
    }
    Engine->setMaxWidth(Value);
    invalidate(EInvalidationReason::IVisual);
}

void TextWidget::setEnableTextOuter(bool Value)
{
    Engine->setEnableOuterRender(Value);
    invalidate(EInvalidationReason::Clipping);
}

void TextWidget::setBackgroundColor(Color Value)
{
    if (BackgroundColor == Value)
    {
        return;
    }
    BackgroundColor = Value;
    invalidate(EInvalidationReason::Paint);
}

std::string const& TextWidget::text() const noexcept
{
    return Engine->text();
}

std::string const& TextWidget::fontPath() const noexcept
{
    return FontPath;
}

Color TextWidget::color() const noexcept
{
    return Engine->color();
}

float TextWidget::fontSize() const noexcept
{
    return Engine->fontSize();
}

float TextWidget::pixelScale() const noexcept
{
    return Engine->pixelScale();
}

float TextWidget::maxWidth() const noexcept
{
    return Engine->maxWidth();
}

bool TextWidget::isEnableTextOuter() const noexcept
{
    return Engine->isEnableOuterRender();
}

Vec2f TextWidget::onMeasure(MeasureConstraints Constraints) const
{
    (void)Constraints;
    ensureConfigured();
    syncPixelScale();
    Vec2f Size = Engine->measure();
    Size.y() *= LineHeight;   // 行高倍数(规格 line-height)
    return Size;
}

void TextWidget::setOverflow(ETextOverflow Value)
{
    if (Overflow == Value)
    {
        return;
    }
    Overflow = Value;
    if (Value != ETextOverflow::Ellipsis)
    {
        // 离开省略号态: 还原原文.
        if (!FullText.empty())
        {
            Engine->setText(FullText);
        }
        EllipsisWidth = -1.0f;
    }
    invalidate(EInvalidationReason::IVisual);
}

void TextWidget::applyEllipsis(float MaxWidth)
{
    std::string Current = Engine->text();
    if (Current.empty())
    {
        return;
    }
    if (FullText.empty())
    {
        FullText = Current;
    }
    if (EllipsisWidth == MaxWidth)
    {
        return;   // 同宽度已截断
    }
    if (MaxWidth > EllipsisWidth && EllipsisWidth > 0)
    {
        // 宽度变大: 还原原文再截断.
        Engine->setText(FullText);
        Current = FullText;
    }
    Engine->setMaxWidth(0);
    if (Engine->measure().x() <= MaxWidth)
    {
        EllipsisWidth = MaxWidth;
        return;
    }
    // 按码点逐减 + "…" 直到放得下(冷路径; 文本长度有限).
    auto EngineProbe = FontService::self().createTextLayoutEngine();
    EngineProbe->setFontSize(Engine->fontSize());
    EngineProbe->setPixelScale(Engine->pixelScale());
    std::vector<char32_t> Codepoints;
    size_t Offset = 0;
    while (Offset < Current.size())
    {
        char32_t Ch;
        uint32_t Units;
        if (!infra::unicode::impl::decodeCheckedUtf8(
                Current.data() + Offset, Current.size() - Offset,
                infra::unicode::EOnInvalid::Replace, &Ch, &Units))
        {
            break;
        }
        Codepoints.push_back(Ch);
        Offset += Units;
    }
    for (size_t Keep = Codepoints.size(); Keep > 0; --Keep)
    {
        std::string Candidate;
        size_t ByteOffset = 0;
        size_t KeptCount = 0;
        while (KeptCount < Keep)
        {
            char32_t Ch;
            uint32_t Units;
            (void)infra::unicode::impl::decodeCheckedUtf8(
                Current.data() + ByteOffset, Current.size() - ByteOffset,
                infra::unicode::EOnInvalid::Replace, &Ch, &Units);
            Candidate.append(Current.data() + ByteOffset, Units);
            ByteOffset += Units;
            ++KeptCount;
        }
        Candidate += "…";
        EngineProbe->setText(Candidate);
        if (EngineProbe->measure().x() <= MaxWidth)
        {
            Engine->setText(Candidate);
            break;
        }
    }
    EllipsisWidth = MaxWidth;
    invalidate(EInvalidationReason::IVisual);
}

void TextWidget::onArrange(Rect LocalContent)
{
    (void)LocalContent;
    ensureConfigured();
    syncPixelScale();
    Rect const B = bounds();
    if (!WordWrap && Overflow == ETextOverflow::Ellipsis && B.W > 0)
    {
        applyEllipsis(B.W);
    }
    // 对齐偏移(文本/行高富余空间按水平/垂直对齐分配).
    Vec2f const TextSize = Engine->measure();
    float const HFactor = HorizontalAlignment == EAlignment::Center ? 0.5f
        : (HorizontalAlignment == EAlignment::End ? 1.0f : 0.0f);
    float const VFactor = VerticalAlignment == EAlignment::Center ? 0.5f
        : (VerticalAlignment == EAlignment::End ? 1.0f : 0.0f);
    AlignOffset = {std::max(0.0f, B.W - TextSize.x()) * HFactor,
                   std::max(0.0f, B.H - TextSize.y()) * VFactor};
}

void TextWidget::onPaint(PaintContext& Context) const
{
    if (BackgroundColor.a() > 0)
    {
        Rect const Bounds = bounds();
        Context.fillRect({0, 0, Bounds.W, Bounds.H}, BackgroundColor);
    }
    ensureConfigured();
    syncPixelScale();
    if (AlignOffset.x() != 0 || AlignOffset.y() != 0)
    {
        Context.pushTransform(Transform{1, 0, 0, 1, AlignOffset.x(), AlignOffset.y()});
        Engine->paint(Context);
        Context.popTransform();
    }
    else
    {
        Engine->paint(Context);
    }
}

bool TextWidget::shouldClipSelf() const noexcept
{
    return !Engine->isEnableOuterRender();
}

void TextWidget::onInvalidateTextures()
{
    // 评审 P1-1: 字形图集重建 → 旧 TextLayout 的纹理句柄失效, 强制重排.
    Engine->invalidateLayout();
    invalidate(EInvalidationReason::Paint);
}

} // namespace caelum::ui
