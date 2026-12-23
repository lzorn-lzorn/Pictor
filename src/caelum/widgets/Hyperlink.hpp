// Hyperlink.hpp — 超链接(规格 Hyperlink): TextBlock 子类 + 链接语义.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/widgets/TextWidget.hpp>

#include <string>

namespace caelum::ui {

class PICTOR_CORE_API Hyperlink : public TextWidget {
public:
    using ClickCallback = Delegate<void()>;

    Hyperlink();

    // 链接地址.
    void setUrl(std::string Value);
    [[nodiscard]] std::string const& url() const noexcept { return Url; }

    // 是否新窗口打开(经平台 URL 服务).
    void setOpenInNew(bool Value) noexcept { OpenInNew = Value; }
    [[nodiscard]] bool isOpenInNew() const noexcept { return OpenInNew; }

    // 是否下划线.
    void setUnderline(bool Value);
    [[nodiscard]] bool isUnderline() const noexcept { return Underline; }

    // 常态/悬停/已访问颜色.
    void setColor(Color Value);
    [[nodiscard]] Color color() const noexcept { return LinkColor; }
    void setHoverColor(Color Value);
    [[nodiscard]] Color hoverColor() const noexcept { return HoverColor; }
    void setVisitedColor(Color Value);
    [[nodiscard]] Color visitedColor() const noexcept { return VisitedColor; }

    // 点击回调(未消费时经 IUrlOpenService 打开链接, 平台服务接入后生效).
    ClickCallback& click() noexcept { return Click; }

protected:
    void onPaint(PaintContext& Context) const override;
    void onStateChanged(EWidgetState OldState, EWidgetState NewState) override;
    [[nodiscard]] ECursorShape cursorShape() const noexcept override { return ECursorShape::Hand; }
    void describe(AccessibilityNode& Node) const override;

    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;

private:
    std::string Url;
    bool OpenInNew{true};
    bool Underline{true};
    bool Visited{false};
    Color LinkColor{0.0f, 0.4f, 0.8f, 1};
    Color HoverColor{0.0f, 0.31f, 0.63f, 1};
    Color VisitedColor{0.5f, 0.0f, 0.5f, 1};
    ClickCallback Click;
};

} // namespace caelum::ui
