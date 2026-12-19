// PaintContext.hpp — 绘制上下文(§4.2 原语全集): onPaint 的产物收集器.
//
// 与参考实现一致: 图元使用逻辑坐标; 变换/裁剪/透明度三类栈, push/pop 必须
// 配对(栈平衡由 CAELUM_ASSERT 在 Debug 执法); 顶点在 append 时烘焙当前
// 变换与透明度, 裁剪矩形写入批次.
//
// 当前原语子集(参考实现的收敛版; 虚线/九宫格/文本运行随后续里程碑补):
//   drawLine/drawRect/strokeRect/fillRect/fillRoundedRect/strokeRoundedRect/
//   fillCircle/strokeCircle/drawPoint/fillPath/strokePath/drawImage
//   push/pop Clip(含 IgnoreParentClip)/Transform/Opacity

#pragma once

#include <caelum/ui/DrawList.hpp>
#include <caelum/ui/IRenderer.hpp>

#include <optional>
#include <span>
#include <vector>

namespace caelum::ui {

class PaintContext
{
public:
    // DrawList: 本帧累积目标(调用方帧间复用); Renderer: 可选, 供控件绘制期上传纹理.
    explicit PaintContext(UIDrawList& DrawList, IUIRenderer* Renderer = nullptr);

    [[nodiscard]] IUIRenderer* GetRenderer() const noexcept { return Renderer; }

    // ---- 图元(逻辑坐标; 粗细必须为有限非负) ----
    void DrawLine(Point Start, Point End, Color Tint, float Thickness = 1);
    void DrawRect(Rect Rect_, Color Tint, float Thickness = 1);
    void StrokeRect(Rect Rect_, Color Tint, float Thickness = 1);
    void FillRect(Rect Rect_, Color Tint);
    void FillRoundedRect(Rect Rect_, float Radius, Color Tint);
    void StrokeRoundedRect(Rect Rect_, float Radius, Color Tint, float Thickness = 1);
    void FillCircle(Point Center, float Radius, Color Tint);
    void StrokeCircle(Point Center, float Radius, Color Tint, float Thickness = 1);
    // 实心圆点(Thickness 为直径).
    void DrawPoint(Point Position, Color Tint, float Thickness = 1);
    // 任意路径填充(凸多边形三角扇, 需至少 3 点)与描边(线段折线).
    void FillPath(std::span<Point const> Points, Color Tint);
    void StrokePath(std::span<Point const> Points, Color Tint, float Thickness = 1, bool Closed = false);
    // 图片(图集 UV 子区域 + 调制色).
    void DrawImage(TextureHandle Texture, Rect Destination, Rect SourceUV = {0, 0, 1, 1},
                   Color Tint = {1, 1, 1, 1});

    // ---- 三类栈(异常安全: 失败路径同样弹出) ----
    void PushClip(Rect Rect_, bool IgnoreParentClip = false);   // IgnoreParentClip: tooltip 越界绘制(§4.3)
    void PopClip();
    void PushTransform(Transform const& Transform_);
    void PopTransform();
    void PushOpacity(float Opacity);
    void PopOpacity();

private:
    void AppendMesh(std::span<UIVertex const> Vertices, std::span<std::uint32_t const> Indices,
                    TextureHandle Texture);
    [[nodiscard]] std::optional<Rect> EffectiveClip() const noexcept;
    [[nodiscard]] Transform const& CurrentTransform() const noexcept;
    [[nodiscard]] float CurrentOpacity() const noexcept;

    UIDrawList& DrawList;
    IUIRenderer* Renderer;
    std::vector<std::optional<Rect>> Clips{std::nullopt};   // 栈底 = 无裁剪
    std::vector<Transform> Transforms{Transform{}};         // 栈底 = 单位变换
    std::vector<float> Opacities{1.0f};                     // 栈底 = 1
};

} // namespace caelum::ui
