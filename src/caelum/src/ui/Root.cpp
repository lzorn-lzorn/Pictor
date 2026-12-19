#include <caelum/ui/Root.hpp>

#include <caelum/ui/PaintContext.hpp>
#include <caelum/ui/widgets/CanvasPanel.hpp>

namespace caelum::ui {

UiRoot::UiRoot() : Dispatcher_(*this)
{
    // 根自身不接受事件: 空区域点击命中为空 → 清焦点(点背景桌面惯例, §5.3).
    SetAcceptEvents(false);
}

UiRoot::~UiRoot()
{
    // 先于成员析构清空子树(基类成员在其后析构), 保证子控件销毁回调
    // (OnChildDetached) 到达时路由层仍存活(§5.2 悬空防护).
    ClearChildren();
}

void UiRoot::SetLogicalSize(Size Size)
{
    SetBounds({0, 0, Size.W, Size.H});
}

Size UiRoot::GetLogicalSize() const noexcept
{
    Rect const B = GetBounds();
    return {B.W, B.H};
}

void UiRoot::SetDpiScale(float Scale) noexcept
{
    if (DpiScale_ == Scale)
    {
        return;
    }
    DpiScale_ = Scale;
    Invalidate(EInvalidationReason::IVisual);   // §3.5: 布局缓存整体作废
}

void UiRoot::ProcessPointerEvent(UiPointerEvent Event)
{
    Event.FrameId = FrameId_;
    Dispatcher_.ProcessPointerEvent(Event);
}

void UiRoot::ProcessKeyEvent(UiKeyEvent Event)
{
    Dispatcher_.ProcessKeyEvent(Event);
}

void UiRoot::ProcessTextEvent(UiTextEvent Event)
{
    Dispatcher_.ProcessTextEvent(Event);
}

bool UiRoot::Frame()
{
    // 布局消费(参考模型: 根 IVisual 脏 → 全树重排; 测量缓存吸收重复测量成本,
    // 静态 UI 稳态零布局 §3.3).
    if (IsInvalidated(EInvalidationReason::IVisual))
    {
        Arrange(GetBounds());
    }
    const bool Dirty = IsInvalidated(PaintInvalidationReasons);
    if (Dirty)
    {
        DrawList_.Clear();               // 帧间复用缓冲(§15.2)
        PaintContext Context(DrawList_);
        Paint(Context);                  // 内部消费 Paint 族失效(参考语义)
    }
    ++FrameId_;
    return Dirty;
}

} // namespace caelum::ui
