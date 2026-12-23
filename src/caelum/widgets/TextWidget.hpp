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
#include <vector>

namespace caelum::ui {

// 文本溢出(规格 Overflow 子集).
enum class ETextOverflow : uint8_t {
    Clip,       // 裁剪
    Ellipsis,   // 省略号截断(单行; 按可用宽度)
};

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
    // 字重(400 = 常规; 当前排版引擎按回退链选择, 字段先存储供后续接入).
    void setFontWeight(float Value);
    [[nodiscard]] float fontWeight() const noexcept { return FontWeight; }

    // 背景色(alpha > 0 时先于文本绘制填充矩形).
    void setBackgroundColor(Color Value);
    [[nodiscard]] Color backgroundColor() const noexcept { return BackgroundColor; }

    // ---- 排版字段(先存储; 排版引擎按能力逐步接入) ----
    void setWordWrap(bool Value) noexcept { WordWrap = Value; }
    [[nodiscard]] bool wordWrap() const noexcept { return WordWrap; }
    void setLineHeight(float Value) noexcept { LineHeight = Value; }
    [[nodiscard]] float lineHeight() const noexcept { return LineHeight; }
    void setHorizontalAlignment(EAlignment Value) noexcept { HorizontalAlignment = Value; }
    [[nodiscard]] EAlignment horizontalAlignment() const noexcept { return HorizontalAlignment; }
    void setVerticalAlignment(EAlignment Value) noexcept { VerticalAlignment = Value; }
    [[nodiscard]] EAlignment verticalAlignment() const noexcept { return VerticalAlignment; }
    void setRollbackFont(std::string Value) { RollbackFont = std::move(Value); }
    [[nodiscard]] std::string const& rollbackFont() const noexcept { return RollbackFont; }
    void setFontFamily(std::vector<std::string> Value) { FontFamily = std::move(Value); }
    [[nodiscard]] std::vector<std::string> const& fontFamily() const noexcept { return FontFamily; }
    void setOverflow(ETextOverflow Value);
    [[nodiscard]] ETextOverflow overflow() const noexcept { return Overflow; }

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
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    bool shouldClipSelf() const noexcept override;
    // 纹理失效(评审 P1-1): 字形图集重建后强制重新排版(旧布局引用已销毁
    // 的图集纹理句柄).
    void onInvalidateTextures() override;

private:
    void ensureConfigured() const;

    void syncPixelScale() const;

    // 省略号截断(按可用宽度; 冷路径; 缓存上次截断宽度).
    void applyEllipsis(float MaxWidth);

    std::unique_ptr<TextLayoutEngine> Engine;
    std::string FontPath;
    float FontWeight{400.0f};
    Color BackgroundColor{0, 0, 0, 0};
    bool WordWrap{false};
    float LineHeight{1.2f};
    EAlignment HorizontalAlignment{EAlignment::Start};
    EAlignment VerticalAlignment{EAlignment::Center};
    ETextOverflow Overflow{ETextOverflow::Clip};
    std::string RollbackFont;
    std::vector<std::string> FontFamily;
    std::string FullText;            // 截断前的原文(宽度恢复时还原)
    mutable Vec2f AlignOffset{};
    mutable float EllipsisWidth{-1.0f};
    mutable bool IsConfigured{false};
    bool PixelScaleExplicit{false};   // 显式 setPixelScale 后不再跟随 DPI
};

} // namespace caelum::ui
