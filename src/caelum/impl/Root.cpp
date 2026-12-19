#include <caelum/Root.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/CanvasPanel.hpp>

#include <caelum/impl/DestroyQueue.hpp>

#include <utility>

namespace caelum::ui {

UiRoot::UiRoot() : Dispatcher_(*this)
{
    // 根自身不接受事件: 空区域点击命中为空 → 清焦点(点背景桌面惯例, §5.3).
    SetAcceptEvents(false);
    // 延迟销毁队列(评审 P0-1): 子树经 Slot 挂接时继承本队列.
    SetDestroyQueue(std::make_shared<WidgetDestroyQueue>());
}

UiRoot::~UiRoot()
{
    // 先于成员析构清空子树(基类成员在其后析构), 保证子控件销毁回调
    // (OnChildDetached) 到达时路由层仍存活(§5.2 悬空防护).
    ClearChildren();
    FlushPendingDestroy();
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
    FlushPendingDestroy();   // 评审 P0-1: 事件末尾统一析构被延迟销毁的控件
}

void UiRoot::ProcessKeyEvent(UiKeyEvent Event)
{
    Dispatcher_.ProcessKeyEvent(Event);
    FlushPendingDestroy();
}

void UiRoot::ProcessTextEvent(UiTextEvent Event)
{
    Dispatcher_.ProcessTextEvent(Event);
    FlushPendingDestroy();
}

void UiRoot::FlushPendingDestroy()
{
    if (auto const& Queue = GetDestroyQueue())
    {
        // 换出批次后析构: 析构链不触碰正在派发的状态(此时已不在派发中).
        std::vector<std::unique_ptr<Widget>> Batch;
        Batch.swap(Queue->Pending);
        Batch.clear();
    }
}

bool UiRoot::IsDispatching() const noexcept
{
    auto const& Queue = GetDestroyQueue();
    return Queue && Queue->IsDispatching();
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
        PaintContext Context(DrawList_, Renderer_);
        Paint(Context);                  // 内部消费 Paint 族失效(参考语义);
                                         // 干净子树经分段缓存重发射(评审 P2-9)
    }
    ++FrameId_;
    return Dirty;
}

} // namespace caelum::ui
