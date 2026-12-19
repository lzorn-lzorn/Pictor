#include <caelum/CanvasPanel.hpp>

#include <caelum/PaintContext.hpp>

#include <caelum/Error.hpp>

#include <cmath>
#include <utility>

namespace caelum::ui {

CanvasSlot::CanvasSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

Layout CanvasSlot::Layout_() const noexcept
{
    return GetLayout();
}

void CanvasSlot::SetAnchors(Anchors const& Value)
{
    Layout L = Layout_();
    L.Anchor = Value;
    SetLayout(L);
}

Anchors CanvasSlot::GetAnchors() const noexcept
{
    return Layout_().Anchor;
}

void CanvasSlot::SetPosition(Vec2f Value)
{
    Layout L = Layout_();
    L.Position = Value;
    SetLayout(L);
}

Vec2f CanvasSlot::GetPosition() const noexcept
{
    return Layout_().Position;
}

void CanvasSlot::SetSize(Vec2f Value)
{
    Layout L = Layout_();
    L.Size = Value;
    SetLayout(L);
}

Vec2f CanvasSlot::GetSize() const noexcept
{
    return Layout_().Size;
}

void CanvasSlot::SetAlignment(Vec2f Value)
{
    Layout L = Layout_();
    L.Pivot = Value;
    SetLayout(L);
}

Vec2f CanvasSlot::GetAlignment() const noexcept
{
    return Layout_().Pivot;
}

void CanvasSlot::SetOffsets(Vec2f StartMargin, Vec2f EndMargin)
{
    Layout L = Layout_();
    L.StartMargin = StartMargin;
    L.EndMargin = EndMargin;
    SetLayout(L);
}

void CanvasSlot::SetRotation(float Value)
{
    Layout L = Layout_();
    L.Rotation = Value;
    SetLayout(L);
}

float CanvasSlot::GetRotation() const noexcept
{
    return Layout_().Rotation;
}

void CanvasSlot::SetZOrder(int Value) noexcept
{
    if (ZOrder_ == Value)
    {
        return;
    }
    ZOrder_ = Value;
    // Z 序属于父面板的 ChildOrder: 绘制与命中索引缓存随之重建(B1, 参考已内置).
    GetParent()->Invalidate(EInvalidationReason::ChildOrder);
}

int CanvasSlot::GetZOrder() const noexcept
{
    return ZOrder_;
}

std::unique_ptr<PanelSlot> CanvasPanel::CreateSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<CanvasSlot>(*this, std::move(Child));
}

CanvasSlot& CanvasPanel::AddChildToCanvas(std::unique_ptr<Widget> Child)
{
    // AddSlot 经由 CreateSlot 创建 CanvasSlot, 这里安全下转.
    return static_cast<CanvasSlot&>(AddSlot(std::move(Child)));
}

#ifndef NDEBUG
void CanvasPanel::SetEnablePaintBorder(bool Value) noexcept
{
    EnablePaintBorder_ = Value;
    Invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::SetEnablePaintDashedBorder(bool Value) noexcept
{
    EnablePaintDashedBorder_ = Value;
    Invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::SetBorderColor(Color Value)
{
    if (!std::isfinite(Value.R) || !std::isfinite(Value.G) ||
        !std::isfinite(Value.B) || !std::isfinite(Value.A))
    {
        ThrowInvalidArgument("Border color must be finite");
    }
    BorderColor_ = Value;
    Invalidate(EInvalidationReason::Paint);
}

void CanvasPanel::SetBorderThickness(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        ThrowInvalidArgument("Border thickness must be positive and finite");
    }
    BorderThickness_ = Value;
    Invalidate(EInvalidationReason::Paint);
}

namespace {
// 沿矩形四边分段描画虚线(评审 P3: 原实现虚线分支与实线相同).
void PaintDashedBorder(PaintContext& Context, Rect Bounds, Color Tint, float Thickness)
{
    constexpr float Dash = 4.0f;
    constexpr float Gap = 4.0f;
    constexpr float Step = Dash + Gap;
    // 上边
    for (float X = 0; X < Bounds.W; X += Step)
    {
        Context.DrawLine({X, 0}, {std::min(X + Dash, Bounds.W), 0}, Tint, Thickness);
    }
    // 下边
    for (float X = 0; X < Bounds.W; X += Step)
    {
        Context.DrawLine({X, Bounds.H}, {std::min(X + Dash, Bounds.W), Bounds.H}, Tint, Thickness);
    }
    // 左边
    for (float Y = 0; Y < Bounds.H; Y += Step)
    {
        Context.DrawLine({0, Y}, {0, std::min(Y + Dash, Bounds.H)}, Tint, Thickness);
    }
    // 右边
    for (float Y = 0; Y < Bounds.H; Y += Step)
    {
        Context.DrawLine({Bounds.W, Y}, {Bounds.W, std::min(Y + Dash, Bounds.H)}, Tint, Thickness);
    }
}
} // namespace
#endif

void CanvasPanel::OnPaint(PaintContext& Context) const
{
#ifndef NDEBUG
    Rect const Bounds = GetBounds();
    if (EnablePaintBorder_)
    {
        Context.StrokeRect({0, 0, Bounds.W, Bounds.H}, BorderColor_, BorderThickness_);
    }
    else if (EnablePaintDashedBorder_)
    {
        PaintDashedBorder(Context, {0, 0, Bounds.W, Bounds.H}, BorderColor_, BorderThickness_);
    }
#else
    (void)Context;
#endif
}

} // namespace caelum::ui
