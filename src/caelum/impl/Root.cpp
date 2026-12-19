#include <caelum/Root.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/CanvasPanel.hpp>

#include <caelum/impl/DestroyQueue.hpp>

#include <utility>

namespace caelum::ui {

UiRoot::UiRoot() : Dispatcher(*this)
{
    // 根自身不接受事件: 空区域点击命中为空 → 清焦点(点背景桌面惯例, §5.3).
    setAcceptEvents(false);
    // 延迟销毁队列(评审 P0-1): 子树经 Slot 挂接时继承本队列.
    setDestroyQueue(std::make_shared<WidgetDestroyQueue>());
}

UiRoot::~UiRoot()
{
    // 先于成员析构清空子树(基类成员在其后析构), 保证子控件销毁回调
    // (onChildDetached) 到达时路由层仍存活(§5.2 悬空防护).
    clearChildren();
    flushPendingDestroy();
}

void UiRoot::setLogicalSize(Size LogicalSize)
{
    // 尺寸未变不重复排版: setBounds 会无条件 invalidate(IVisual), 而引擎
    // 每帧都会以交换链尺寸调用本函数 —— 不早退会导致每帧全树重排,
    // 重排路径下裁剪/分段缓存失效(其 clip 塌缩), 画面只剩部分元素.
    Rect const Current = bounds();
    if (Current.X == 0.0f && Current.Y == 0.0f &&
        Current.W == LogicalSize.x() && Current.H == LogicalSize.y())
    {
        return;
    }
    setBounds({0, 0, LogicalSize.x(), LogicalSize.y()});
}

Size UiRoot::logicalsize() const noexcept
{
    Rect const B = bounds();
    return {B.W, B.H};
}

void UiRoot::setDpiScale(float Scale) noexcept
{
    if (DpiScale == Scale)
    {
        return;
    }
    DpiScale = Scale;
    invalidate(EInvalidationReason::IVisual);   // §3.5: 布局缓存整体作废
}

void UiRoot::processPointerEvent(UiPointerEvent Event)
{
    Event.FrameId = FrameId;
    Dispatcher.processPointerEvent(Event);
    flushPendingDestroy();   // 评审 P0-1: 事件末尾统一析构被延迟销毁的控件
}

void UiRoot::ProcessKeyEvent(UiKeyEvent Event)
{
    Dispatcher.ProcessKeyEvent(Event);
    flushPendingDestroy();
}

void UiRoot::ProcessTextEvent(UiTextEvent Event)
{
    Dispatcher.ProcessTextEvent(Event);
    flushPendingDestroy();
}

void UiRoot::flushPendingDestroy()
{
    if (auto const& Queue = destroyQueue())
    {
        // 换出批次后析构: 析构链不触碰正在派发的状态(此时已不在派发中).
        // 缓冲为成员复用(§15.1): 每事件构造局部 vector 在 Debug STL 下
        // 会分配迭代器代理, 打破指针移动零分配指标.
        DestroyBatch.swap(Queue->Pending);
        DestroyBatch.clear();
    }
}

bool UiRoot::isDispatching() const noexcept
{
    auto const& Queue = destroyQueue();
    return Queue && Queue->isDispatching();
}

bool UiRoot::frame()
{
    // 布局消费(参考模型: 根 IVisual 脏 → 全树重排; 测量缓存吸收重复测量成本,
    // 静态 UI 稳态零布局 §3.3).
    if (isinvalidated(EInvalidationReason::IVisual))
    {
        arrange(bounds());
    }

    // 渲染器协议(§4.1): 开始帧 → 提交绘制列表 → 结束帧.
    // ReuseBuffers = 未变更帧(保留模式: 复用 GPU 缓冲跳过上传, §4.4).
    bool FrameStarted = true;
    if (Renderer)
    {
        UIFrameInfo Info;
        Info.LogicalSize = bounds().sizeOf();
        Info.PixelSize   = bounds().sizeOf();   // DPI=1 约定: 逻辑 = 像素
        Info.ClearColor  = {};
        FrameStarted = Renderer->canBeginFrame(Info);
    }

    const bool Dirty = isinvalidated(PaintInvalidationReasons);
    if (Dirty)
    {
        DrawList.clear();               // 帧间复用缓冲(§15.2)
        PaintContext Context(DrawList, Renderer);
        paint(Context);                  // 内部消费 paint 族失效(参考语义);
                                         // 干净子树经分段缓存重发射(评审 P2-9)
    }

    if (FrameStarted && Renderer)
    {
        Renderer->submitDrawList(DrawList, !Dirty);
        Renderer->endFrame();
    }
    ++FrameId;
    return Dirty;
}

} // namespace caelum::ui
