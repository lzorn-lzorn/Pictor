// Border.hpp — 边框容器(规格 Border): 圆角 + 描边 + 背景 + 内边距.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class PICTOR_CORE_API Border : public ContentWidget
{
public:
    Border() = default;

    // 边框宽度, px(0 = 无描边).
    void setBorderWidth(float Value);
    [[nodiscard]] float borderWidth() const noexcept { return BorderWidth; }

    // 边框颜色.
    void setBorderColor(Color Value);
    [[nodiscard]] Color borderColor() const noexcept { return BorderColor; }

    // 圆角半径, px.
    void setCornerRadius(float Value);
    [[nodiscard]] float cornerRadius() const noexcept { return CornerRadius; }

    // 背景色(alpha 0 = 透明).
    void setBackgroundColor(Color Value);
    [[nodiscard]] Color backgroundColor() const noexcept { return BackgroundColor; }

    // 内容区内边距.
    void setPadding(EdgeInsets Value);
    [[nodiscard]] EdgeInsets padding() const noexcept { return Padding; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;

private:
    float BorderWidth{1.0f};
    Color BorderColor{1, 1, 1, 1};
    float CornerRadius{0.0f};
    Color BackgroundColor{0, 0, 0, 0};
    EdgeInsets Padding{};
};

} // namespace caelum::ui
