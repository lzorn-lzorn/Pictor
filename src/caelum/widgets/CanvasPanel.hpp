// CanvasPanel.hpp — 画布面板与画布插槽(参考实现 CanvasPanel/CanvasSlot 的直译).
//
// CanvasSlot: 锚点(归一化 0..1)/偏移/尺寸/对齐/旋转 + 显式 Z 序(§3.2c);
// 值大者后绘制、先命中; 相等时按添加顺序。
// CanvasPanel: 子控件按各自锚点/偏移/对齐/尺寸独立放置(§3.2c)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class CanvasPanel;

class PICTOR_CORE_API CanvasSlot : public PanelSlot
{
public:
    CanvasSlot(Widget& Parent, std::unique_ptr<Widget> Child);

    // 锚点(Min 与 Max 相等为固定轴, 不相等为拉伸轴).
    void setAnchors(Anchors const& Value);
    void setAnchors(Vec2f Min, Vec2f Max) { setAnchors(Anchors{Min, Max}); }
    Anchors anchors() const noexcept;
    // 位置与尺寸(固定轴生效; 拉伸轴忽略 Position/Size).
    void setPosition(Vec2f Value);
    Vec2f position() const noexcept;
    void setSize(Vec2f Value);
    Vec2f size() const noexcept;
    // 对齐(即 Layout::Pivot, 0..1: 锚点处落在自身哪个比例位置).
    void setAlignment(Vec2f Value);
    Vec2f alignment() const noexcept;
    // 拉伸轴两端偏移(固定轴忽略).
    void setOffsets(Vec2f StartMargin, Vec2f EndMargin);
    // 旋转(绕轴心, 弧度, 逆时针为正).
    void setRotation(float Value);
    float rotation() const noexcept;
    // Z 序: 值越大越靠前(后绘制、先命中); 相等时按添加顺序.
    void setZOrder(int32_t Value) noexcept;
    int zOrder() const noexcept override;

    // ---- 显式字段追踪(规格: 显式给出的 anchors/position/size/pivot 覆盖
    //      layout 预设; 未显式给出的方向按预设填充, 与 json 键序无关) ----
    void applyPreset(LayoutPreset Preset);
    bool isAnchorExplicit() const noexcept { return AnchorExplicit; }
    bool isPositionExplicit() const noexcept { return PositionExplicit; }
    bool isSizeExplicit() const noexcept { return SizeExplicit; }
    bool isPivotExplicit() const noexcept { return PivotExplicit; }

private:
    Layout currentLayout() const noexcept;
    int ZOrder{};
    bool AnchorExplicit{false};
    bool PositionExplicit{false};
    bool SizeExplicit{false};
    bool PivotExplicit{false};
};

class PICTOR_CORE_API CanvasPanel : public PanelWidget
{
public:
    // 把子控件加入画布并返回其专用 CanvasSlot, 便于随后配置锚点/偏移/尺寸/Z 序.
    CanvasSlot& addChildToCanvas(std::unique_ptr<Widget> Child);

    // ---- 背景: 纯色或垂直渐变(json "background" / "background-top" +
    //    "background-bottom"); 渐变两端相同时退化为纯色 ----
    void setBackground(Color Value);
    [[nodiscard]] Color backgroundTop() const noexcept { return BackgroundTop; }
    void setBackgroundTop(Color Value);
    void setBackgroundBottom(Color Value);

    // 是否裁切超出面板的子控件(json "clip-children"; 默认 true).
    void setClipChildren(bool Value) noexcept;
    [[nodiscard]] bool isClipChildren() const noexcept { return ClipChildren; }

#ifndef NDEBUG
    // debug 调试边框(实线/虚线).
    void setEnablepaintBorder(bool Value) noexcept;
    bool isEnablepaintBorder() const noexcept { return EnablePaintBorder; }
    void setEnablepaintDashedBorder(bool Value) noexcept;
    bool isEnablepaintDashedBorder() const noexcept { return EnablePaintDashedBorder; }
    void setBorderColor(Color Value);
    Color borderColor() const noexcept { return BorderColor; }
    void setBorderThickness(float Value);
    float borderThickness() const noexcept { return BorderThickness; }
#endif

protected:
    std::unique_ptr<PanelSlot> createSlot(std::unique_ptr<Widget> Child) override;
    void onPaint(PaintContext& Context) const override;
    // 裁切子控件语义: clip-children=false 时允许子控件越界绘制.
    bool shouldClipSelf() const noexcept override { return ClipChildren; }

private:
    Color BackgroundTop{0, 0, 0, 0};
    Color BackgroundBottom{0, 0, 0, 0};
    bool ClipChildren{true};
#ifndef NDEBUG
    bool EnablePaintBorder{false};
    bool EnablePaintDashedBorder{false};
    Color BorderColor{1, 0, 0, 1};
    float BorderThickness{1.0f};
#endif
};

} // namespace caelum::ui
