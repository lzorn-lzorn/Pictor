// TextWidget.cpp — 文本控件: 描述变更 → 引擎惰性重建 + 失效传播.

#include <caelum/widgets/TextWidget.hpp>

#include <caelum/Error.hpp>
#include <caelum/PaintContext.hpp>

#include <cmath>
#include <utility>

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
    Engine->setText(Value);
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
    return Engine->measure();
}

void TextWidget::onPaint(PaintContext& Context) const
{
    ensureConfigured();
    syncPixelScale();
    Engine->paint(Context);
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
