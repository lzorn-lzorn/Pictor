// Panel.hpp — 半透明底面板(ContentWidget): 背景色 + 圆角 + 单一内容子控件.
//
// 用途: 描述文件中给控件组加半透明衬底(视觉分区); 自身不响应事件
// (acceptEvents=false 由描述文件设置), 命中直接落到子级.

#pragma once

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class Panel : public ContentWidget {
public:
    Panel() = default;

    void setBackgroundColor(Color Value);
    [[nodiscard]] Color backgroundColor() const noexcept { return BackgroundColor; }

    void setCornerRadius(float Value);
    [[nodiscard]] float cornerRadius() const noexcept { return CornerRadius; }

protected:
    void onPaint(PaintContext& Context) const override;

private:
    Color BackgroundColor{0.0f, 0.0f, 0.0f, 0.5f};
    float CornerRadius{8.0f};
};

} // namespace caelum::ui
