// ScrollBox.cpp — 滚动容器实现(内容偏移 + 视口裁剪 + 滚动条).

#include <caelum/widgets/ScrollBox.hpp>

#include <caelum/PaintContext.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace caelum::ui {

ScrollBox::ScrollBox()
{
    setAcceptEvents(true);
}

void ScrollBox::setScrollMode(EScrollMode Value)
{
    if (Mode == Value)
    {
        return;
    }
    Mode = Value;
    invalidate(EInvalidationReason::IVisual);
}

void ScrollBox::setShowScrollbar(bool Value)
{
    if (ShowScrollbar == Value)
    {
        return;
    }
    ShowScrollbar = Value;
    invalidate(EInvalidationReason::Paint);
}

void ScrollBox::setScrollbarPosition(EScrollbarPosition Value)
{
    if (BarPosition == Value)
    {
        return;
    }
    BarPosition = Value;
    invalidate(EInvalidationReason::Paint);
}

void ScrollBox::setScrollStep(float Value)
{
    Value = std::max(1.0f, Value);
    ScrollStep = Value;
}

size_t ScrollBox::getChildCount() const noexcept
{
    return ChildSlot && ChildSlot->child() ? 1 : 0;
}

Widget* ScrollBox::getChildAt(size_t Index) noexcept
{
    return Index == 0 ? child() : nullptr;
}

Widget const* ScrollBox::getChildAt(size_t Index) const noexcept
{
    return Index == 0 ? child() : nullptr;
}

bool ScrollBox::attachChild(std::unique_ptr<Widget> Child)
{
    if (!Child)
    {
        return false;
    }
    setChild(std::move(Child));
    return true;
}

Widget* ScrollBox::child() noexcept
{
    return ChildSlot ? ChildSlot->child() : nullptr;
}

Widget const* ScrollBox::child() const noexcept
{
    return ChildSlot ? ChildSlot->child() : nullptr;
}

void ScrollBox::setChild(std::unique_ptr<Widget> Child)
{
    ChildSlot = std::make_unique<LeafSlot>(*this, std::move(Child));
    Offset = {};
    invalidate(EInvalidationReason::IVisual);
}

void ScrollBox::setScrollOffset(Vec2f Value)
{
    scrollTo(Value);
}

void ScrollBox::scrollTo(Vec2f Value)
{
    Vec2f const Range = scrollRange();
    Vec2f const Clamped{std::clamp(Value.x(), 0.0f, Range.x()), std::clamp(Value.y(), 0.0f, Range.y())};
    TargetOffset = Clamped;
    if (!SmoothScroll)
    {
        Offset = Clamped;
    }
    if (Offset != Clamped)
    {
        invalidate(EInvalidationReason::IVisual);
    }
}

bool ScrollBox::wantsTick() const noexcept
{
    return SmoothScroll && Offset != TargetOffset;
}

void ScrollBox::onTick(float DeltaSeconds)
{
    // 指数逼近(1 - e^-kt): 帧率无关的平滑滚动.
    float const T = std::min(1.0f, DeltaSeconds * 12.0f);
    Offset = {Offset.x() + (TargetOffset.x() - Offset.x()) * T,
              Offset.y() + (TargetOffset.y() - Offset.y()) * T};
    if (std::abs(Offset.x() - TargetOffset.x()) < 0.5f) Offset.x() = TargetOffset.x();
    if (std::abs(Offset.y() - TargetOffset.y()) < 0.5f) Offset.y() = TargetOffset.y();
    invalidate(EInvalidationReason::IVisual);
}

Vec2f ScrollBox::scrollRange() const
{
    Vec2f const Content = CachedContent;
    Rect const B = bounds();
    return {std::max(0.0f, Content.x() - B.W), std::max(0.0f, Content.y() - B.H)};
}

Vec2f ScrollBox::onMeasure(MeasureConstraints Constraints) const
{
    // 滚动轴: 内容自然尺寸(无界); 非滚动轴: 继承约束.
    MeasureConstraints Inner = Constraints;
    bool const ScrollsX = Mode == EScrollMode::Horizontal || Mode == EScrollMode::Both;
    bool const ScrollsY = Mode == EScrollMode::Vertical || Mode == EScrollMode::Both;
    if (ScrollsX)
    {
        Inner.MaxW = std::numeric_limits<float>::infinity();
    }
    if (ScrollsY)
    {
        Inner.MaxH = std::numeric_limits<float>::infinity();
    }
    Vec2f Desired{};
    if (Widget const* Child = child())
    {
        Desired = Child->measure(Inner);
    }
    // 自身: 非滚动轴取内容, 滚动轴压缩到约束(默认高度 0 → 由 slot 决定).
    float const OutW = ScrollsX ? std::min(Desired.x(), Constraints.MaxW) : Desired.x();
    float const OutH = ScrollsY ? std::min(Desired.y(), Constraints.MaxH) : Desired.y();
    return {OutW, OutH};
}

void ScrollBox::onArrange(Rect)
{
    // 内容尺寸缓存(供滚动范围/滚动条).
    CachedContent = {};
    if (Widget const* Child = child())
    {
        CachedContent = Child->measure({0, std::numeric_limits<float>::infinity(),
                                        0, std::numeric_limits<float>::infinity()});
    }
    // 内容变化后夹取偏移.
    scrollTo(Offset);
}

void ScrollBox::arrangeChildren(Rect)
{
    if (!ChildSlot || !ChildSlot->child())
    {
        return;
    }
    // 内容排布: 自然尺寸, 原点平移 (-Offset)(在 arrange 后经 onArrange 缓存).
    Rect const B = bounds();
    float const W = std::max(B.W, CachedContent.x());
    float const H = std::max(B.H, CachedContent.y());
    ChildSlot->arrange({-Offset.x(), -Offset.y(), W, H});
}

void ScrollBox::paintChildren(PaintContext& Context) const
{
    if (!ChildSlot || !ChildSlot->child())
    {
        return;
    }
    // 视口裁剪(内容可能超出; 自身 shouldClipSelf 已裁剪, 显式 pushClip 兜底).
    Rect const B = bounds();
    Context.pushClip({0, 0, B.W, B.H});
    ChildSlot->child()->paint(Context);
    Context.popClip();
}

Widget const* ScrollBox::hitTestChildren(Point Position) const
{
    if (!ChildSlot || !ChildSlot->child())
    {
        return nullptr;
    }
    // 子控件本地坐标 = 视口坐标 + 偏移.
    Point const Local{Position.x() + Offset.x(), Position.y() + Offset.y()};
    return ChildSlot->child()->hitTest(Local);
}

std::optional<Rect> ScrollBox::thumbRect(bool VerticalAxis) const
{
    if (!ShowScrollbar)
    {
        return std::nullopt;
    }
    Rect const B = bounds();
    Vec2f const Content = CachedContent;
    if (VerticalAxis)
    {
        if (Content.y() <= B.H)
        {
            return std::nullopt;
        }
        float const Track = std::max(0.0f, B.H - 4.0f);
        float const Thumb = std::max(16.0f, Track * B.H / Content.y());
        float const MaxY = Track - Thumb;
        float const Y = 2.0f + (Offset.y() / std::max(1e-3f, Content.y() - B.H)) * MaxY;
        float const X = BarPosition == EScrollbarPosition::Right ? B.W - ScrollbarThickness : 0.0f;
        return Rect{X, Y, ScrollbarThickness, Thumb};
    }
    if (Content.x() <= B.W)
    {
        return std::nullopt;
    }
    float const Track = std::max(0.0f, B.W - 4.0f);
    float const Thumb = std::max(16.0f, Track * B.W / Content.x());
    float const MaxX = Track - Thumb;
    float const X = 2.0f + (Offset.x() / std::max(1e-3f, Content.x() - B.W)) * MaxX;
    float const Y = B.H - ScrollbarThickness;
    return Rect{X, Y, Thumb, ScrollbarThickness};
}

void ScrollBox::onPaint(PaintContext& Context) const
{
    // 滚动条(thumb 与 thumbRect 同计算; 拖动见 onPointerDown/Moved).
    Color const BarColor{0.5f, 0.5f, 0.55f, 0.8f};
    bool const ScrollsX = Mode == EScrollMode::Horizontal || Mode == EScrollMode::Both;
    bool const ScrollsY = Mode == EScrollMode::Vertical || Mode == EScrollMode::Both;
    if (ScrollsY)
    {
        if (auto Thumb = thumbRect(true))
        {
            Context.fillRoundedRect(*Thumb, ScrollbarThickness * 0.5f, BarColor);
        }
    }
    if (ScrollsX)
    {
        if (auto Thumb = thumbRect(false))
        {
            Context.fillRoundedRect(*Thumb, ScrollbarThickness * 0.5f, BarColor);
        }
    }
}

bool ScrollBox::applyScroll(float Dx, float Dy)
{
    bool const ScrollsX = Mode == EScrollMode::Horizontal || Mode == EScrollMode::Both;
    bool const ScrollsY = Mode == EScrollMode::Vertical || Mode == EScrollMode::Both;
    Vec2f const Range = scrollRange();
    Vec2f NewOffset = TargetOffset;
    bool AtEdge = true;
    if (ScrollsX && Dx != 0)
    {
        NewOffset.x() = std::clamp(TargetOffset.x() + Dx, 0.0f, Range.x());
        AtEdge = AtEdge && (NewOffset.x() == TargetOffset.x());
    }
    if (ScrollsY && Dy != 0)
    {
        NewOffset.y() = std::clamp(TargetOffset.y() + Dy, 0.0f, Range.y());
        AtEdge = AtEdge && (NewOffset.y() == TargetOffset.y());
    }
    if (NewOffset != TargetOffset)
    {
        scrollTo(NewOffset);   // 经平滑通道(Offset 缓动逼近目标)
        return true;
    }
    return !AtEdge;
}

EventReply ScrollBox::onPointerDown(UIPointerEvent const&, Point LocalPoint)
{
    // 按下滚动条 thumb → 开始拖动(捕获随路由层按下语义; Move 只送本控件).
    auto const Vert = thumbRect(true);
    auto const Horz = thumbRect(false);
    if (Vert && Vert->contains(LocalPoint))
    {
        DraggingThumb = true;
        DraggingVertical = true;
        DragGrab = LocalPoint.y() - Vert->Y;
        return EventReplyHandled;
    }
    if (Horz && Horz->contains(LocalPoint))
    {
        DraggingThumb = true;
        DraggingVertical = false;
        DragGrab = LocalPoint.x() - Horz->X;
        return EventReplyHandled;
    }
    return EventReplyUnhandled;
}

EventReply ScrollBox::onPointerMoved(UIPointerEvent const&, Point LocalPoint)
{
    if (!DraggingThumb)
    {
        return EventReplyUnhandled;
    }
    Rect const B = bounds();
    Vec2f const Content = CachedContent;
    Vec2f const Range = scrollRange();
    if (DraggingVertical && Content.y() > B.H)
    {
        float const Track = std::max(0.0f, B.H - 4.0f);
        float const Thumb = std::max(16.0f, Track * B.H / Content.y());
        float const MaxY = Track - Thumb;
        float const Fraction = std::clamp((LocalPoint.y() - DragGrab - 2.0f) / std::max(1e-3f, MaxY),
                                          0.0f, 1.0f);
        scrollTo({Offset.x(), Range.y() * Fraction});
    }
    else if (!DraggingVertical && Content.x() > B.W)
    {
        float const Track = std::max(0.0f, B.W - 4.0f);
        float const Thumb = std::max(16.0f, Track * B.W / Content.x());
        float const MaxX = Track - Thumb;
        float const Fraction = std::clamp((LocalPoint.x() - DragGrab - 2.0f) / std::max(1e-3f, MaxX),
                                          0.0f, 1.0f);
        scrollTo({Range.x() * Fraction, Offset.y()});
    }
    return EventReplyHandled;
}

EventReply ScrollBox::onPointerUp(UIPointerEvent const&, Point)
{
    if (!DraggingThumb)
    {
        return EventReplyUnhandled;
    }
    DraggingThumb = false;
    return EventReplyHandled;
}

EventReply ScrollBox::onPointerWheel(UIPointerEvent const& Event, Point)
{
    float const Dx = Event.ScrollX * ScrollStep;
    float const Dy = Event.ScrollY * ScrollStep;
    if (Dx == 0 && Dy == 0)
    {
        return EventReplyUnhandled;
    }
    bool const Consumed = applyScroll(Dx, Dy);
    // 未到底时消费(阻止外层滚动), 到底时放行(滚轮链式冒泡).
    return Consumed ? EventReplyHandled : EventReplyUnhandled;
}

} // namespace caelum::ui
