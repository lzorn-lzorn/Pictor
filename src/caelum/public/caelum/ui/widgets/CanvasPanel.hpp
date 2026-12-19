// CanvasPanel.hpp — 画布面板与画布插槽(参考实现 CanvasPanel/CanvasSlot 的直译).
//
// CanvasSlot: 锚点(归一化 0..1)/偏移/尺寸/对齐/旋转 + 显式 Z 序(§3.2c);
// 值大者后绘制、先命中; 相等时按添加顺序。
// CanvasPanel: 子控件按各自锚点/偏移/对齐/尺寸独立放置(§3.2c)。

#pragma once

#include <caelum/ui/Widget.hpp>

namespace caelum::ui {

class CanvasPanel;

class CanvasSlot : public PanelSlot
{
public:
    CanvasSlot(Widget& Parent, std::unique_ptr<Widget> Child);

    // 锚点(Min 与 Max 相等为固定轴, 不相等为拉伸轴).
    void SetAnchors(Anchors const& Value);
    void SetAnchors(Vec2f Min, Vec2f Max) { SetAnchors(Anchors{Min, Max}); }
    Anchors GetAnchors() const noexcept;
    // 位置与尺寸(固定轴生效; 拉伸轴忽略 Position/Size).
    void SetPosition(Vec2f Value);
    Vec2f GetPosition() const noexcept;
    void SetSize(Vec2f Value);
    Vec2f GetSize() const noexcept;
    // 对齐(即 Layout::Pivot, 0..1: 锚点处落在自身哪个比例位置).
    void SetAlignment(Vec2f Value);
    Vec2f GetAlignment() const noexcept;
    // 拉伸轴两端偏移(固定轴忽略).
    void SetOffsets(Vec2f StartMargin, Vec2f EndMargin);
    // 旋转(绕轴心, 弧度, 逆时针为正).
    void SetRotation(float Value);
    float GetRotation() const noexcept;
    // Z 序: 值越大越靠前(后绘制、先命中); 相等时按添加顺序.
    void SetZOrder(int Value) noexcept;
    int GetZOrder() const noexcept override;

private:
    Layout Layout_() const noexcept;
    int ZOrder_{};
};

class CanvasPanel : public PanelWidget
{
public:
    // 把子控件加入画布并返回其专用 CanvasSlot, 便于随后配置锚点/偏移/尺寸/Z 序.
    CanvasSlot& AddChildToCanvas(std::unique_ptr<Widget> Child);

#ifndef NDEBUG
    // debug 调试边框(实线/虚线).
    void SetEnablePaintBorder(bool Value) noexcept;
    bool IsEnablePaintBorder() const noexcept { return EnablePaintBorder_; }
    void SetEnablePaintDashedBorder(bool Value) noexcept;
    bool IsEnablePaintDashedBorder() const noexcept { return EnablePaintDashedBorder_; }
    void SetBorderColor(Color Value);
    Color GetBorderColor() const noexcept { return BorderColor_; }
    void SetBorderThickness(float Value);
    float GetBorderThickness() const noexcept { return BorderThickness_; }
#endif

protected:
    std::unique_ptr<PanelSlot> CreateSlot(std::unique_ptr<Widget> Child) override;
    void OnPaint(PaintContext& Context) const override;

private:
#ifndef NDEBUG
    bool EnablePaintBorder_{false};
    bool EnablePaintDashedBorder_{false};
    Color BorderColor_{1, 0, 0, 1};
    float BorderThickness_{1.0f};
#endif
};

} // namespace caelum::ui
