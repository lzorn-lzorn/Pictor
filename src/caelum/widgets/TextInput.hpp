// TextInput.hpp — 输入框(规格 TextInput): 单/多行文本编辑 + IME.
//
// 编辑缓冲按 UTF-8 字节串存储, 光标为字节偏移; 导航/删除经
// infra::unicode::decodeCheckedUtf8 做码点感知(多字节字符整体移动/删除).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/widgets/Widget.hpp>

#include <string>

namespace caelum::ui {

// 输入类型(规格 InputType).
enum class EInputType : uint8_t {
    Text,
    Number,
    Email,
    Password,   // 自动掩码显示
};

class PICTOR_CORE_API TextInput : public LeafWidget, public ITextInputHandler {
public:
    using ChangeCallback = Delegate<void(std::string const&)>;
    using SubmitCallback = Delegate<void(std::string const&)>;

    TextInput();

    // 当前文本.
    void setValue(std::string Value);
    [[nodiscard]] std::string const& value() const noexcept { return Buffer; }

    // 占位文字.
    void setPlaceholder(std::string Value);
    [[nodiscard]] std::string const& placeholder() const noexcept { return Placeholder; }

    // 是否可编辑.
    void setEditable(bool Value) noexcept { Editable = Value; }
    [[nodiscard]] bool isEditable() const noexcept { return Editable; }

    // 是否多行.
    void setMultiline(bool Value);
    [[nodiscard]] bool isMultiline() const noexcept { return Multiline; }

    // 最大长度(字符数); 0 = 不限.
    void setMaxLength(int32_t Value) noexcept { MaxLength = Value; }
    [[nodiscard]] int32_t maxLength() const noexcept { return MaxLength; }

    // 输入类型(Number/Email 基础校验; Password 掩码).
    void setInputType(EInputType Value);
    [[nodiscard]] EInputType inputType() const noexcept { return InputType; }

    // 获得焦点时全选.
    void setSelectAllOnFocus(bool Value) noexcept { SelectAllOnFocus = Value; }
    [[nodiscard]] bool isSelectAllOnFocus() const noexcept { return SelectAllOnFocus; }

    // 事件.
    ChangeCallback& change() noexcept { return Change; }
    SubmitCallback& submit() noexcept { return Submit; }

    // ---- ITextInputHandler ----
    void handleTextEvent(UITextEvent const& Event) override;
    [[nodiscard]] bool wantsKeyForText(UIKeyEvent const&) const override { return true; }
    // 文本路由入口: Dispatcher 经此发现聚焦控件的文本处理器(基类默认 nullptr).
    [[nodiscard]] ITextInputHandler* asTextInputHandler() noexcept override { return this; }

    // 编辑 API(供代码驱动).
    void selectAll();
    void clearSelection() noexcept;

    void setFontSize(float Value);
    [[nodiscard]] float fontSize() const noexcept { return FontSize; }
    void setTextColor(Color Value);
    [[nodiscard]] Color textColor() const noexcept { return TextColor; }
    void setBackgroundColor(Color Value);
    [[nodiscard]] Color backgroundColor() const noexcept { return Background; }
    void setPadding(Padding Value);
    [[nodiscard]] Padding padding() const noexcept { return PaddingValue; }
    void setPreferredSize(Vec2f Value);
    [[nodiscard]] Vec2f preferredSize() const noexcept { return PreferredSize; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    void describe(AccessibilityNode& Node) const override;
    [[nodiscard]] ECursorShape cursorShape() const noexcept override { return ECursorShape::IBeam; }
    [[nodiscard]] bool paintsFocusRing() const noexcept override { return true; }

    EventReply onPointerDown(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onkeydown(UIKeyEvent const& Event) override;
    void onFocusGained() override;
    void onFocusLost() override;

private:
    void notifyChanged();
    void insertText(std::string_view Text, bool BypassValidation = false);
    void deleteBackward();
    void deleteForward();
    void moveCursor(int32_t Direction);   // -1 左 / +1 右(按码点)
    // 基础校验(Number/Email); 合法返回 true.
    [[nodiscard]] bool validateCodepoint(char32_t Ch) const;
    // 掩码显示文本.
    [[nodiscard]] std::string displayText() const;
    // 文本码点数(掩码/长度用).
    [[nodiscard]] size_t codepointCount(std::string_view Text) const;

    std::string Buffer;
    size_t Cursor{0};            // 字节偏移(0..Buffer.size())
    size_t SelectionAnchor{0};
    bool HasSelection{false};
    // IME 组合态(组合串的替换区间; 组合更新先删旧再插新, 避免重复文本).
    size_t CompositionStart{0};
    bool Composing{false};
    std::string Placeholder;
    bool Editable{true};
    bool Multiline{false};
    int32_t MaxLength{0};
    EInputType InputType{EInputType::Text};
    bool SelectAllOnFocus{false};
    float FontSize{16};
    Color TextColor{1, 1, 1, 1};
    Color Background{0.1f, 0.1f, 0.12f, 1};
    Color PlaceholderColor{0.55f, 0.55f, 0.6f, 1};
    Padding PaddingValue{8, 6, 8, 6};
    Vec2f PreferredSize{160, 34};
    ChangeCallback Change;
    SubmitCallback Submit;
};

} // namespace caelum::ui
