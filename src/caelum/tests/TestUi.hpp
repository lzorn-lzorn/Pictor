// TestUi.hpp — 测试共享工具: 固色盒控件 / 事件工厂 / 记录控件.

#pragma once

#include "TestFramework.hpp"

#include <caelum/PaintContext.hpp>
#include <caelum/Root.hpp>
#include <caelum/WidgetGeometry.hpp>
#include <caelum/Button.hpp>
#include <caelum/CanvasPanel.hpp>
#include <caelum/FlexibleBox.hpp>

#include <cmath>
#include <string>
#include <vector>

namespace caelum::test {

using namespace caelum;
using namespace caelum::ui;

// 固色盒: 可测量/可绘制的叶子控件(布局与绘制测试的基元).
class SolidBox : public LeafWidget
{
public:
    SolidBox()
    {
        setAcceptEvents(true);
    }

    Vec2f Desired{};
    Color Tint{1, 1, 1, 1};

protected:
    Vec2f onMeasure(MeasureConstraints) const override { return Desired; }
    void onPaint(PaintContext& Context) const override
    {
        Context.fillRect({0, 0, bounds().W, bounds().H}, Tint);
    }
};

// 记录控件: 记录全部输入钩子调用顺序(路由语义测试用).
class Recorder : public LeafWidget
{
public:
    struct Entry
    {
        std::string Kind;   // Down/Up/Clicked/Moved/Enter/Leave/Wheel/KeyDown/DragStarted
        Point Local;
        uint32_t Button{};
        uint8_t Clicks{1};
        EKey Key{EKey::None};
        bool KeyDown{};
    };

    Recorder(bool Accepts = true)
    {
        setAcceptEvents(Accepts);
    }

    Vec2f Desired{};
    std::vector<Entry> Log;

    void clear() { Log.clear(); }

protected:
    Vec2f onMeasure(MeasureConstraints) const override { return Desired; }
    EventReply onPointerDown(UiPointerEvent const& E, Point L) override
    {
        Log.push_back({"Down", L, E.Button, E.Clicks});
        return EventReplyHandled;
    }
    EventReply onPointerUp(UiPointerEvent const& E, Point L) override
    {
        Log.push_back({"Up", L, E.Button, E.Clicks});
        return EventReplyHandled;
    }
    EventReply onPointerClicked(UiPointerEvent const& E, Point L) override
    {
        Log.push_back({"Clicked", L, E.Button, E.Clicks});
        return EventReplyHandled;
    }
    EventReply onPointerMoved(UiPointerEvent const& E, Point L) override
    {
        Log.push_back({"Moved", L, E.Button, E.Clicks});
        return EventReplyHandled;
    }
    EventReply onPointerEnter(UiPointerEvent const&, Point L) override
    {
        Log.push_back({"Enter", L, 0, 1});
        return EventReplyHandled;
    }
    EventReply onPointerLeave(UiPointerEvent const&, Point L) override
    {
        Log.push_back({"Leave", L, 0, 1});
        return EventReplyHandled;
    }
    EventReply onPointerWheel(UiPointerEvent const& E, Point L) override
    {
        Log.push_back({"Wheel", L, E.Button, E.Clicks});
        return EventReplyHandled;
    }
    EventReply onkeydown(UiKeyEvent const& E) override
    {
        Log.push_back({"KeyDown", {}, 0, 1, E.Key, true});
        return EventReplyHandled;
    }
    void onDragStarted(UiDragEvent const& E) override
    {
        Log.push_back({"DragStarted", E.StartWindow, 0, 1});
    }
};

// 记录面板(可嵌套): Enter/Leave 顺序观察(悬停链 diff 测试, §5.2).
class RecorderPanel : public CanvasPanel
{
public:
    RecorderPanel()
    {
        setAcceptEvents(true);
    }

    // 共享日志(跨控件顺序断言): 空则使用自身日志.
    std::vector<std::string>* Shared{nullptr};
    std::string Name;
    std::vector<std::string> LocalLog;

    void AddLog(std::string Kind)
    {
        if (Shared)
        {
            Shared->push_back(Name + ":" + std::move(Kind));
        }
        else
        {
            LocalLog.push_back(std::move(Kind));
        }
    }

protected:
    EventReply onPointerEnter(UiPointerEvent const&, Point) override
    {
        AddLog("Enter");
        return EventReplyHandled;
    }
    EventReply onPointerLeave(UiPointerEvent const&, Point) override
    {
        AddLog("Leave");
        return EventReplyHandled;
    }
};

// 事件工厂(坐标 = 窗口逻辑坐标).
inline UiPointerEvent down(float X, float Y, uint32_t Button = 0, uint8_t Clicks = 1)
{
    return {EPointerAction::Down, Button, Clicks, X, Y, 0, 0, 0, 0, ERoutePhase::Target};
}
inline UiPointerEvent up(float X, float Y, uint32_t Button = 0, uint8_t Clicks = 1)
{
    return {EPointerAction::Up, Button, Clicks, X, Y, 0, 0, 0, 0, ERoutePhase::Target};
}
inline UiPointerEvent move(float X, float Y)
{
    return {EPointerAction::Move, 0, 1, X, Y, 0, 0, 0, 0, ERoutePhase::Target};
}
inline UiPointerEvent scroll(float X, float Y, float Dx, float Dy)
{
    return {EPointerAction::Scroll, 0, 1, X, Y, Dx, Dy, 0, 0, ERoutePhase::Target};
}
inline UiKeyEvent keydown(EKey Key, EKeyModifier Mod = EKeyModifier::None)
{
    return {true, Key, Mod, false, 0};
}
inline UiKeyEvent keyup(EKey Key)
{
    return {false, Key, EKeyModifier::None, false, 0};
}

// 构造一个"按钮"布局的根并排布: 便于路由测试直接开始.
inline std::unique_ptr<UiRoot> makeRoot(float W = 800, float H = 600)
{
    auto Root = std::make_unique<UiRoot>();
    Root->setLogicalSize({W, H});
    return Root;
}

// 把控件挂到根画布并排布(返回控件引用); 启用自动尺寸(期望尺寸驱动排布).
template<class T>
T& attach(UiRoot& Root, std::unique_ptr<T> Widget)
{
    auto& Canvas = static_cast<CanvasPanel&>(Root);   // UiRoot 即 CanvasPanel
    T& Result = *Widget;
    Canvas.addChildToCanvas(std::move(Widget)).setAutoSize(true);
    return Result;
}

// 挂到父画布并启用自动尺寸(嵌套画布子项用).
inline CanvasSlot& addAuto(CanvasPanel& Panel, std::unique_ptr<Widget> Child)
{
    CanvasSlot& Slot = Panel.addChildToCanvas(std::move(Child));
    Slot.setAutoSize(true);
    return Slot;
}

} // namespace caelum::test
