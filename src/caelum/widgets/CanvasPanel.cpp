#include <caelum/widgets/CanvasPanel.hpp>

#include <caelum/PaintContext.hpp>

#include <caelum/Error.hpp>

#include <cmath>
#include <utility>

namespace caelum::ui {

CanvasSlot::CanvasSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

Layout CanvasSlot::currentLayout() const noexcept
{
    return layout();
}

void CanvasSlot::setAnchors(Anchors const& Value)
{
    Layout L = currentLayout();
    L.Anchor = Value;
    setLayout(L);
    AnchorExplicit = true;
}

Anchors CanvasSlot::anchors() const noexcept
{
    return currentLayout().Anchor;
}

void CanvasSlot::setPosition(Vec2f Value)
{
    Layout L = currentLayout();
    L.Position = Value;
    setLayout(L);
    PositionExplicit = true;
}

Vec2f CanvasSlot::position() const noexcept
{
    return currentLayout().Position;
}

void CanvasSlot::setSize(Vec2f Value)
{
    Layout L = currentLayout();
    L.Size = Value;
    setLayout(L);
    SizeExplicit = true;
}

Vec2f CanvasSlot::size() const noexcept
{
    return currentLayout().Size;
}

void CanvasSlot::setAlignment(Vec2f Value)
{
    Layout L = currentLayout();
    L.Pivot = Value;
    setLayout(L);
    PivotExplicit = true;
}

Vec2f CanvasSlot::alignment() const noexcept
{
    return currentLayout().Pivot;
}

void CanvasSlot::applyPreset(LayoutPreset Preset)
{
    // 规格: 预设只填充未显式给出的部分(anchors/position/size/pivot);
    // 显式字段覆盖预设, 与 json 键序无关.
    Layout L = currentLayout();
    Layout PresetLayout;
    PresetLayout.setPreset(Preset);
    if (!AnchorExplicit)
    {
        L.Anchor = PresetLayout.Anchor;
    }
    if (!PivotExplicit)
    {
        L.Pivot = PresetLayout.Pivot;
    }
    if (!PositionExplicit)
    {
        L.Position = PresetLayout.Position;
    }
    if (!SizeExplicit)
    {
        L.Size = PresetLayout.Size;
    }
    L.StartMargin = PresetLayout.StartMargin;
    L.EndMargin = PresetLayout.EndMargin;
    setLayout(L);
}

void CanvasSlot::setOffsets(Vec2f StartMargin, Vec2f EndMargin)
{
    Layout L = currentLayout();
    L.StartMargin = StartMargin;
    L.EndMargin = EndMargin;
    setLayout(L);
}

void CanvasSlot::setRotation(float Value)
{
    Layout L = currentLayout();
    L.Rotation = Value;
    setLayout(L);
}

float CanvasSlot::rotation() const noexcept
{
    return currentLayout().Rotation;
}

void CanvasSlot::setZOrder(int32_t Value) noexcept
{
    if (ZOrder == Value)
    {
        return;
    }
    ZOrder = Value;
    // Z 序属于父面板的 ChildOrder: 绘制与命中索引缓存随之重建(B1, 参考已内置).
    parent()->invalidate(EInvalidationReason::ChildOrder);
}

int CanvasSlot::zOrder() const noexcept
{
    return ZOrder;
}

std::unique_ptr<PanelSlot> CanvasPanel::createSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<CanvasSlot>(*this, std::move(Child));
}

CanvasSlot& CanvasPanel::addChildToCanvas(std::unique_ptr<Widget> Child)
{
    // addSlot 经由 createSlot 创建 CanvasSlot, 这里安全下转.
    return static_cast<CanvasSlot&>(addSlot(std::move(Child)));
}

void CanvasPanel::setBackground(Color Value)
{
    setBackgroundTop(Value);
    setBackgroundBottom(Value);
}

void CanvasPanel::setBackgroundTop(Color Value)
{
    if (BackgroundTop == Value)
    {
        return;
    }
    BackgroundTop = Value;
    invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::setBackgroundBottom(Color Value)
{
    if (BackgroundBottom == Value)
    {
        return;
    }
    BackgroundBottom = Value;
    invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::setClipChildren(bool Value) noexcept
{
    if (ClipChildren == Value)
    {
        return;
    }
    ClipChildren = Value;
    invalidate(EInvalidationReason::Clipping);
}

#ifndef NDEBUG
void CanvasPanel::setEnablepaintBorder(bool Value) noexcept
{
    EnablePaintBorder = Value;
    invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::setEnablepaintDashedBorder(bool Value) noexcept
{
    EnablePaintDashedBorder = Value;
    invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::setBorderColor(Color Value)
{
    if (!std::isfinite(Value.r()) || !std::isfinite(Value.g()) ||
        !std::isfinite(Value.b()) || !std::isfinite(Value.a()))
    {
        throwInvalidArgument("Border color must be finite");
    }
    BorderColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::setBorderThickness(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("Border thickness must be positive and finite");
    }
    BorderThickness = Value;
    invalidate(EInvalidationReason::Paint);
}

namespace {
// 沿矩形四边分段描画虚线(评审 P3: 原实现虚线分支与实线相同).
void paintDashedBorder(PaintContext& Context, Rect Bounds, Color Tint, float Thickness)
{
    constexpr float Dash = 4.0f;
    constexpr float Gap = 4.0f;
    constexpr float Step = Dash + Gap;
    // 上边
    for (float X = 0; X < Bounds.W; X += Step)
    {
        Context.drawLine({X, 0}, {std::min(X + Dash, Bounds.W), 0}, Tint, Thickness);
    }
    // 下边
    for (float X = 0; X < Bounds.W; X += Step)
    {
        Context.drawLine({X, Bounds.H}, {std::min(X + Dash, Bounds.W), Bounds.H}, Tint, Thickness);
    }
    // 左边
    for (float Y = 0; Y < Bounds.H; Y += Step)
    {
        Context.drawLine({0, Y}, {0, std::min(Y + Dash, Bounds.H)}, Tint, Thickness);
    }
    // 右边
    for (float Y = 0; Y < Bounds.H; Y += Step)
    {
        Context.drawLine({Bounds.W, Y}, {Bounds.W, std::min(Y + Dash, Bounds.H)}, Tint, Thickness);
    }
}
} // namespace
#endif

void CanvasPanel::onPaint(PaintContext& Context) const
{
    Rect const Bounds = bounds();
    if (BackgroundTop.a() > 0 || BackgroundBottom.a() > 0)
    {
        if (BackgroundTop == BackgroundBottom)
        {
            Context.fillRect({0, 0, Bounds.W, Bounds.H}, BackgroundTop);
        }
        else
        {
            Context.fillVerticalGradient({0, 0, Bounds.W, Bounds.H}, BackgroundTop, BackgroundBottom);
        }
    }
#ifndef NDEBUG
    if (EnablePaintBorder)
    {
        Context.strokeRect({0, 0, Bounds.W, Bounds.H}, BorderColor, BorderThickness);
    }
    else if (EnablePaintDashedBorder)
    {
        paintDashedBorder(Context, {0, 0, Bounds.W, Bounds.H}, BorderColor, BorderThickness);
    }
#endif
}

} // namespace caelum::ui
