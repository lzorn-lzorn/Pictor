// RingLoader.hpp — 环形加载器(规格 RingLoader): 轻量旋转指示器, 不带遮罩.
//
// 动画由宿主驱动(引擎帧循环经 setPhase/advance; tick 驱动随窗口封装落地后
// 接入 wantsTick); 绘制为开口圆弧(drawArc)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class PICTOR_CORE_API RingLoader : public LeafWidget {
public:
    RingLoader() = default;

    // 是否旋转(停止时静态开口弧).
    void setSpinning(bool Value) noexcept;
    [[nodiscard]] bool isSpinning() const noexcept { return Spinning; }

    // 环颜色.
    void setColor(Color Value);
    [[nodiscard]] Color color() const noexcept { return RingColor; }

    // 环线宽, px.
    void setThickness(float Value);
    [[nodiscard]] float thickness() const noexcept { return Thickness; }

    // 旋转速度倍率(1.0 = 1 圈/秒).
    void setSpeed(float Value);
    [[nodiscard]] float speed() const noexcept { return Speed; }

    // 固有尺寸, px; 布局未约束时使用.
    void setPreferredSize(Vec2f Value);
    [[nodiscard]] Vec2f preferredSize() const noexcept { return PreferredSize; }

    // 推进相位(弧度; 宿主每帧调用)与读取.
    void advance(float DeltaSeconds);
    void setPhase(float Value) noexcept;
    [[nodiscard]] float phase() const noexcept { return Phase; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    // 帧推进: 旋转时由 UIRoot::tick 驱动相位(§1.7).
    [[nodiscard]] bool wantsTick() const noexcept override { return Spinning; }
    void onTick(float DeltaSeconds) override { advance(DeltaSeconds); }

private:
    bool Spinning{true};
    Color RingColor{1, 1, 1, 1};
    float Thickness{4.0f};
    float Speed{1.0f};
    Vec2f PreferredSize{32, 32};
    float Phase{0.0f};
};

} // namespace caelum::ui
