// Layout.hpp — 布局抽象(参考实现 Layout.hpp 的直译).
//
// IVisual: 可测量/可排布的抽象节点(Widget 与 Slot 共同基类, §2.1);
// Layout: 锚点布局 —— 归一化锚点 + 轴心 + 偏移 + 旋转, 16 种预设(§3.2a).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UiTypes.hpp>

namespace caelum::ui {

void validateLayoutsize(Vec2f Size);
void validateLayoutBounds(Rect Bounds);
// 测量约束校验: 下界必须有限非负, 上界必须 ≥ 下界(允许 +inf = 自然尺寸).
void validateConstraints(MeasureConstraints Constraints);

class IVisual
{
public:
    virtual ~IVisual() = default;
    virtual Vec2f measure(MeasureConstraints Constraints) const = 0;
    virtual void arrange(Rect Bounds) = 0;
};

// 锚点预设(16 种, 参考实现原样).
enum class LayoutPreset : uint8_t
{
    TopLeft, TopCenter, TopRight,
    CenterLeft, Center, CenterRight,
    BottomLeft, BottomCenter, BottomRight,
    StretchTop, StretchCenter, StretchBottom,
    StretchLeft, StretchMiddle, StretchRight,
    StretchAll,
};

struct Anchors
{
    Vec2f Min;
    Vec2f Max;
};

// 布局配置基类(校验非法配置).
class ILayout
{
public:
    virtual ~ILayout() = default;
    virtual void validate() const = 0;
};

// 锚点布局: 基于归一化锚点/轴心/偏移/旋转的布局模型(§3.2a).
struct PICTOR_CORE_API Layout : public ILayout
{
    Anchors Anchor;
    Vec2f Pivot;
    Vec2f Position;
    Vec2f Size;
    Vec2f StartMargin;
    Vec2f EndMargin;
    // 绕轴心 (Pivot) 的旋转, 弧度, 逆时针为正.
    float Rotation{};

    void setPreset(LayoutPreset Preset);
    void validate() const override;
    Rect calculateBounds(Rect ParentContent) const;
};

} // namespace caelum::ui
