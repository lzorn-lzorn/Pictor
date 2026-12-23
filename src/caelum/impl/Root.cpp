#include <caelum/Root.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/widgets/CanvasPanel.hpp>

#include <caelum/impl/DestroyQueue.hpp>

#include <utility>

namespace caelum::ui {

UIRoot::UIRoot() : Dispatcher(*this)
{
    // 根自身不接受事件: 空区域点击命中为空 → 清焦点(点背景桌面惯例, §5.3).
    setAcceptEvents(false);
    // 延迟销毁队列(评审 P0-1): 子树经 Slot 挂接时继承本队列.
    setDestroyQueue(std::make_shared<WidgetDestroyQueue>());
}

UIRoot::~UIRoot()
{
    // 先于成员析构清空子树(基类成员在其后析构), 保证子控件销毁回调
    // (onChildDetached) 到达时路由层仍存活(§5.2 悬空防护).
    clearChildren();
    flushPendingDestroy();
}

void UIRoot::setLogicalSize(Size LogicalSize)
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

Size UIRoot::logicalsize() const noexcept
{
    Rect const B = bounds();
    return {B.W, B.H};
}

void UIRoot::setDpiScale(float Scale) noexcept
{
    if (DpiScale == Scale)
    {
        return;
    }
    DpiScale = Scale;
    invalidate(EInvalidationReason::IVisual);   // §3.5: 布局缓存整体作废
}

void UIRoot::processPointerEvent(UIPointerEvent Event)
{
    Event.FrameId = FrameId;
    Dispatcher.processPointerEvent(Event);
    flushPendingDestroy();   // 评审 P0-1: 事件末尾统一析构被延迟销毁的控件
}

void UIRoot::ProcessKeyEvent(UIKeyEvent Event)
{
    Dispatcher.ProcessKeyEvent(Event);
    flushPendingDestroy();
}

void UIRoot::ProcessTextEvent(UITextEvent Event)
{
    Dispatcher.ProcessTextEvent(Event);
    flushPendingDestroy();
}

void UIRoot::flushPendingDestroy()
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

void UIRoot::rebuildTickables() noexcept
{
    Tickables.clear();
    collectTickables(*this, Tickables);
    TickablesDirty = false;
}

void UIRoot::collectTickables(Widget& Node, std::vector<Widget*>& Out)
{
    if (Node.wantsTick())
    {
        Out.push_back(&Node);
    }
    for (size_t I = 0; I < Node.getChildCount(); ++I)
    {
        if (Widget* Child = Node.getChildAt(I))
        {
            collectTickables(*Child, Out);
        }
    }
}

void UIRoot::tick(float DeltaSeconds)
{
    if (TickablesDirty)
    {
        rebuildTickables();
    }
    for (Widget* Animating : Tickables)
    {
        Animating->onTick(DeltaSeconds);
    }
}

bool UIRoot::isDispatching() const noexcept
{
    auto const& Queue = destroyQueue();
    return Queue && Queue->isDispatching();
}

bool UIRoot::frame()
{
    // 布局消费(参考模型: 根 IVisual 脏 → 全树重排; 测量缓存吸收重复测量成本,
    // 静态 UI 稳态零布局 §3.3).
    if (isInvalidated(EInvalidationReason::IVisual))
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
        // 像素尺寸 = 逻辑尺寸 × DpiScale(§3.5: 物理像素换算由渲染层按
        // dpiScale 完成; 评审 mirfak P1-1 DPI 口径对齐).
        Info.PixelSize   = {bounds().W * DpiScale, bounds().H * DpiScale};
        Info.ClearColor  = {};
        FrameStarted = Renderer->canBeginFrame(Info);
    }
    if (!FrameStarted)
    {
        // 评审 P1-6: 渲染器拒绝开始帧(忙/最小化等)时不消费失效位、不重建
        // 列表 —— 旧实现消费了失效但列表不上屏, 重建的顶点永远丢失(下一帧
        // Dirty=false 直接复用空/旧缓冲). 本帧什么都不做, 失效位留待下帧.
        return false;
    }

    const bool Dirty = isInvalidated(PaintInvalidationReasons);
    if (FrameStarted && Renderer)
    {
        try
        {
            if (Dirty)
            {
                DrawList.clear();               // 帧间复用缓冲(§15.2)
                PaintContext Context(DrawList, Renderer);
                paint(Context);                  // 内部消费 paint 族失效(参考语义);
                                                 // 干净子树经分段缓存重发射(评审 P2-9)
            }
            Renderer->submitDrawList(DrawList, !Dirty);
        }
        catch (...)
        {
            // 评审 P1-7: 异常路径同样结束帧(begin/endFrame 必须配对; 绘制
            // 失败只丢本帧列表, 渲染器状态不悬挂).
            try
            {
                Renderer->endFrame();
            }
            catch (...)
            {
                // endFrame 自身失败: 尽力而为, 原异常优先.
            }
            throw;
        }
        Renderer->endFrame();
    }
    else if (Dirty)
    {
        // 无渲染器(headless/测试): 直接重建(测试断言 DrawList 用).
        DrawList.clear();
        PaintContext Context(DrawList, nullptr);
        paint(Context);
    }
    ++FrameId;
    return Dirty;
}

} // namespace caelum::ui
