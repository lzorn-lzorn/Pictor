// SizeBox.hpp — 尺寸框(规格 SizeBox): 固定/最小/最大约束单子容器.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class PICTOR_CORE_API SizeBox : public ContentWidget
{
public:
    SizeBox() = default;

    void setWidth(float Value);
    [[nodiscard]] float width() const noexcept { return Width; }
    void setHeight(float Value);
    [[nodiscard]] float height() const noexcept { return Height; }
    void setMinWidth(float Value);
    [[nodiscard]] float minWidth() const noexcept { return MinWidth; }
    void setMinHeight(float Value);
    [[nodiscard]] float minHeight() const noexcept { return MinHeight; }
    void setMaxWidth(float Value);
    [[nodiscard]] float maxWidth() const noexcept { return MaxWidth; }
    void setMaxHeight(float Value);
    [[nodiscard]] float maxHeight() const noexcept { return MaxHeight; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;

private:
    float Width{0};
    float Height{0};
    float MinWidth{0};
    float MinHeight{0};
    float MaxWidth{0};
    float MaxHeight{0};
};

} // namespace caelum::ui
