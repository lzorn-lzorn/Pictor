// TextLayoutEngine.hpp — 文字排版引擎(__ui TextLayoutEngine 的收编).
//
// 由 FontService 统一创建(默认字体/回退初始化), 统筹字体/字号/排版/
// 测量/绘制; 描述变化时惰性重建内部 TextLayout. 文本按 UTF-8 严格解码
// (非法序列抛 invalid_argument). 服务未初始化时降级为等宽近似度量
// (headless 可构建可测), 无字形产出.

#pragma once

#include <caelum/FontService.hpp>
#include <caelum/TextLayout.hpp>

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace caelum::ui {

class PaintContext;

class TextLayoutEngine
{
public:
    TextLayoutEngine(TextLayoutEngine const&) = delete;
    TextLayoutEngine& operator=(TextLayoutEngine const&) = delete;

    // ---- 运行时描述(变化后惰性重建布局) ----
    void setText(std::string_view Value);
    // std::format 风格重载: 编译期检查格式串.
    template<class... Args>
    void setText(std::format_string<Args...> Format, Args&&... Arguments)
    {
        setText(std::format(Format, std::forward<Args>(Arguments)...));
    }
    void setFont(FontHandle Value);
    void setFallbackFonts(std::vector<FontHandle> Value);
    void setFontSize(float Value);
    void setPixelScale(float Value);
    void setMaxWidth(float Value);

    // ---- 运行时显示属性(不影响排版) ----
    void setColor(Color Value);
    void setEnableOuterRender(bool Value);

    [[nodiscard]] std::string const& text() const noexcept;
    [[nodiscard]] FontHandle font() const noexcept;
    [[nodiscard]] float fontSize() const noexcept;
    [[nodiscard]] float pixelScale() const noexcept;
    [[nodiscard]] float maxWidth() const noexcept;
    [[nodiscard]] Color color() const noexcept;
    [[nodiscard]] bool isEnableOuterRender() const noexcept;

    // ---- 测量/绘制(首次或描述变化后惰性重建) ----
    [[nodiscard]] Vec2f measure() const;
    void paint(PaintContext& Context) const;

    // 强制重新排版(评审 P1-1: 字形图集经 FontService::invalidateAtlases
    // 重建后, 旧布局持有的纹理句柄已失效 → 置脏, 下帧重建).
    void invalidateLayout() noexcept { Dirty = true; }

private:
    friend class FontService;
    TextLayoutEngine(FontHandle Font, std::vector<FontHandle> Fallbacks);
    void rebuildIfNeeded() const;

    // Font 为 mutable: rebuildIfNeeded(const) 惰性解析默认字体(晚初始化支持).
    mutable FontHandle Font{};
    std::vector<FontHandle> Fallbacks;
    std::string Text;
    float FontSize{16};
    float PixelScale{1};
    float MaxWidth{0};
    Color Tint{1, 1, 1, 1};
    bool EnableOuterRender{false};
    mutable bool Dirty{true};
    mutable bool FallbackMeasure{false};   // 服务未初始化: 等宽近似度量
    mutable TextLayout Layout;
};

} // namespace caelum::ui
