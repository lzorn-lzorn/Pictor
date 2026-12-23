// ComboBox.hpp — 下拉框(规格 ComboBox): 选项列表 + 弹出选择.
//
// 简化弹出: 树内覆盖层(StackPanel 包裹的 ListView), 点外关闭; Overlay 窗口
// 形态随窗口封装里程碑接入.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

#include <string>
#include <vector>

namespace caelum::ui {

struct ComboOption {
    std::string Label;
    std::string Value;
};

class PICTOR_CORE_API ComboBox : public Widget, public ITextInputHandler
{
public:
    ComboBox();

    // 选项(value 必须唯一, 否则加载校验错误).
    void setOptions(std::vector<ComboOption> Options);
    [[nodiscard]] std::vector<ComboOption> const& options() const noexcept { return Options; }

    // 当前选中值数组(multi=false 时最多 1 个).
    void setSelected(std::vector<std::string> Values);
    [[nodiscard]] std::vector<std::string> const& selected() const noexcept { return Selected; }

    void setPlaceholder(std::string Value);
    [[nodiscard]] std::string const& placeholder() const noexcept { return Placeholder; }
    void setSearchable(bool Value) noexcept { Searchable = Value; }
    void setMulti(bool Value) noexcept { Multi = Value; }
    void setMaxVisibleItems(int32_t Value) noexcept { MaxVisibleItems = Value; }

    // 弹出列表是否展开.
    void setOpen(bool Value);
    [[nodiscard]] bool isOpen() const noexcept { return Open; }

    // 搜索串(searchable 时经文本输入累积; 弹出列表按包含过滤).
    void setSearchText(std::string Value);
    [[nodiscard]] std::string const& searchText() const noexcept { return SearchText; }

    [[nodiscard]] std::vector<std::string> validateStructure() override;

    // ---- ITextInputHandler(searchable 键入过滤; 经 asTextInputHandler 路由) ----
    [[nodiscard]] ITextInputHandler* asTextInputHandler() noexcept override { return this; }
    void handleTextEvent(UITextEvent const& Event) override;
    [[nodiscard]] bool wantsKeyForText(UIKeyEvent const& Event) const override;

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    void arrangeChildren(Rect LocalContent) override;
    void paintChildren(PaintContext& Context) const override;
    Widget const* hitTestChildren(Point Position) const override;
    [[nodiscard]] bool shouldClipSelf() const noexcept override { return false; }
    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onkeydown(UIKeyEvent const& Event) override;
    void onFocusLost() override;

private:
    // 显示文本(选中项 label, 多选用逗号连接).
    [[nodiscard]] std::string displayText() const;
    // 过滤后的可见选项(搜索串包含匹配; 空串 = 全部).
    [[nodiscard]] std::vector<ComboOption const*> filteredOptions() const;
    void rebuildPopup();
    // 弹出条目容器(ListView; 简单实现用 VerticalBox + 文本按钮).
    void ensurePopup();

    std::vector<ComboOption> Options;
    std::vector<std::string> Selected;
    std::string Placeholder;
    std::string SearchText;
    bool Searchable{false};
    bool Multi{false};
    int32_t MaxVisibleItems{8};
    bool Open{false};
    float RowHeight{32.0f};
    std::unique_ptr<Widget> Popup;   // 弹出列表(重建式)
    mutable std::vector<ComboOption const*> FilteredScratch;
};

} // namespace caelum::ui
