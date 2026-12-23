// ScrollBox.hpp — 滚动容器(规格 ScrollBox): 单子内容 + 滚轮/滚动条.
//
// 直接派生 Widget(ContentWidget 的 paintChildren 为 final, 无法包装裁剪):
// 自持 LeafSlot, 内容按 (-Offset) 排列, 视口裁剪经 shouldClipSelf.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

// 滚动模式(规格 ScrollMode).
enum class EScrollMode : uint8_t {
    Vertical,
    Horizontal,
    Both,
};

// 滚动条位置(规格 ScrollbarPosition).
enum class EScrollbarPosition : uint8_t {
    Right,
    Left,
};

class PICTOR_CORE_API ScrollBox : public Widget
{
public:
    ScrollBox();

    void setScrollMode(EScrollMode Value);
    [[nodiscard]] EScrollMode scrollMode() const noexcept { return Mode; }
    void setShowScrollbar(bool Value);
    [[nodiscard]] bool isShowScrollbar() const noexcept { return ShowScrollbar; }
    void setScrollbarPosition(EScrollbarPosition Value);
    [[nodiscard]] EScrollbarPosition scrollbarPosition() const noexcept { return BarPosition; }
    void setSmoothScroll(bool Value) noexcept { SmoothScroll = Value; }
    [[nodiscard]] bool isSmoothScroll() const noexcept { return SmoothScroll; }
    void setScrollStep(float Value);
    [[nodiscard]] float scrollStep() const noexcept { return ScrollStep; }

    // 滚动偏移(px; 正值 = 内容向右/下滚动; 越界夹取).
    void setScrollOffset(Vec2f Value);
    [[nodiscard]] Vec2f scrollOffset() const noexcept { return Offset; }
    void scrollTo(Vec2f Value);

    // ---- 单子容器接口(对齐 ContentWidget) ----
    size_t getChildCount() const noexcept final;
    Widget* getChildAt(size_t Index) noexcept final;
    Widget const* getChildAt(size_t Index) const noexcept final;
    bool attachChild(std::unique_ptr<Widget> Child) final;
    Widget* child() noexcept;
    Widget const* child() const noexcept;
    LeafSlot* childSlot() noexcept { return ChildSlot.get(); }
    void setChild(std::unique_ptr<Widget> Child);

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    void arrangeChildren(Rect LocalContent) override;
    void paintChildren(PaintContext& Context) const override;
    Widget const* hitTestChildren(Point Position) const override;
    [[nodiscard]] bool shouldClipSelf() const noexcept override { return true; }
    EventReply onPointerWheel(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerDown(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerMoved(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerUp(UIPointerEvent const& Event, Point LocalPoint) override;
    // 平滑滚动缓动(tick 驱动; smooth-scroll=true 时 Offset 指数逼近目标).
    [[nodiscard]] bool wantsTick() const noexcept override;
    void onTick(float DeltaSeconds) override;

private:
    // 应用滚动(返回是否仍在范围内; 未到底返回 true 供滚轮链式冒泡).
    [[nodiscard]] bool applyScroll(float Dx, float Dy);
    // 当前可滚动范围.
    [[nodiscard]] Vec2f scrollRange() const;
    // 滚动条 thumb 矩形(命中/拖动共用; 与 onPaint 同计算).
    [[nodiscard]] std::optional<Rect> thumbRect(bool VerticalAxis) const;

    EScrollMode Mode{EScrollMode::Vertical};
    bool ShowScrollbar{true};
    EScrollbarPosition BarPosition{EScrollbarPosition::Right};
    bool SmoothScroll{true};
    float ScrollStep{48.0f};
    float ScrollbarThickness{10.0f};
    Vec2f Offset{};
    Vec2f TargetOffset{};          // 平滑滚动目标(Offset 指数逼近)
    bool DraggingThumb{false};
    bool DraggingVertical{false};
    float DragGrab{0.0f};          // 按下点相对 thumb 起点的偏移
    std::unique_ptr<LeafSlot> ChildSlot;
    mutable Vec2f CachedContent{0, 0};
};

} // namespace caelum::ui
