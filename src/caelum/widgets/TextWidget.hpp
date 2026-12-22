// TextWidget.hpp — 文本控件(__ui TextWidget 的收编).
//
// 只存描述信息(文字/字体路径/颜色/字号/像素缩放/最大行宽), 排版/测量/
// 绘制交给内部 TextLayoutEngine(由 FontService 创建): 描述变化惰性重建
// 排版, 测量与绘制使用同一最大行宽规则; EnableTextOuter = true 时允许
// 绘制出自身边界(与 ImageWidget 语义一致).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>
#include <caelum/widgets/Widget.hpp>

#include <memory>
#include <string>
#include <utility>

namespace caelum::ui {

class PICTOR_CORE_API TextWidget : public LeafWidget
{
public:
    TextWidget();
    explicit TextWidget(std::string Text) : TextWidget() { setText(std::move(Text)); }

    void setText(std::string Value);
    void setFontPath(std::string Value);
    void setColor(Color Value);
    void setFontSize(float Value);
    void setPixelScale(float Value);
    void setMaxWidth(float Value);

    /**
     * @param Value false: 字体超出控件边界时被裁剪; true: 允许绘制出自身边界.
     */
    void setEnableTextOuter(bool Value);

    [[nodiscard]] std::string const& text() const noexcept;
    [[nodiscard]] std::string const& fontPath() const noexcept;
    [[nodiscard]] Color color() const noexcept;
    [[nodiscard]] float fontSize() const noexcept;
    [[nodiscard]] float pixelScale() const noexcept;
    [[nodiscard]] float maxWidth() const noexcept;
    [[nodiscard]] bool isEnableTextOuter() const noexcept;

protected:
    // 直接配置内部排版引擎; 基类默认全局(创建时已设), 派生类覆盖以自定义.
    virtual void setupTextLayoutEngine(TextLayoutEngine& Engine) const;

    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    bool shouldClipSelf() const noexcept override;
    // 纹理失效(评审 P1-1): 字形图集重建后强制重新排版(旧布局引用已销毁
    // 的图集纹理句柄).
    void onInvalidateTextures() override;

private:
    void ensureConfigured() const;

    void syncPixelScale() const;

    std::unique_ptr<TextLayoutEngine> Engine;
    std::string FontPath;
    mutable bool IsConfigured{false};
    bool PixelScaleExplicit{false};   // 显式 setPixelScale 后不再跟随 DPI
};

} // namespace caelum::ui
