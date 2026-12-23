// LoadingIndicator.hpp — 加载指示器(规格 LoadingIndicator): 遮罩 + 挡输入.
//
// loading=false: 不绘制、不命中; loading=true: 全矩形遮罩 + 环形指示器 +
// 提示文字; block-input=true 时吞掉自身区域全部指针事件(模态遮罩).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

#include <string>

namespace caelum::ui {

class PICTOR_CORE_API LoadingIndicator : public LeafWidget {
public:
    LoadingIndicator();

    // 是否显示加载状态(驱动可见性/命中).
    void setLoading(bool Value);
    [[nodiscard]] bool isLoading() const noexcept { return Loading; }

    // 确定进度 0..1; indeterminate=true 时忽略.
    void setProgress(float Value);
    [[nodiscard]] float progress() const noexcept { return Progress; }

    // 是否不确定进度(旋转环).
    void setIndeterminate(bool Value);
    [[nodiscard]] bool isIndeterminate() const noexcept { return Indeterminate; }

    // 加载提示文字.
    void setText(std::string Value);
    [[nodiscard]] std::string const& text() const noexcept { return Text; }

    // 是否阻挡下层输入(命中拦截).
    void setBlockInput(bool Value);
    [[nodiscard]] bool isBlockInput() const noexcept { return BlockInput; }

    // 遮罩颜色.
    void setOverlayColor(Color Value);
    [[nodiscard]] Color overlayColor() const noexcept { return OverlayColor; }

    // 指示器尺寸.
    void setSpinnerSize(Vec2f Value);
    [[nodiscard]] Vec2f spinnerSize() const noexcept { return SpinnerSize; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    // 帧推进: 不确定进度旋转环(UIRoot::tick 驱动).
    [[nodiscard]] bool wantsTick() const noexcept override { return Loading && Indeterminate; }
    void onTick(float DeltaSeconds) override {
        Phase += DeltaSeconds * 2.0f;
        invalidate(EInvalidationReason::Paint);   // 动画帧: 持续重绘
    }

    EventReply onPointerDown(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerMoved(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerWheel(UIPointerEvent const& Event, Point LocalPoint) override;

private:
    bool Loading{false};
    float Progress{0.0f};
    bool Indeterminate{true};
    std::string Text;
    bool BlockInput{true};
    Color OverlayColor{0, 0, 0, 0.5f};
    Vec2f SpinnerSize{32, 32};
    mutable float Phase{0.0f};
};

} // namespace caelum::ui
