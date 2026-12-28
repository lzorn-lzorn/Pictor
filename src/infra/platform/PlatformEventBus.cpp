// PlatformEventBus.cpp — 平台事件总线接入实现: 接线 / 拆线 / 转投桥.
//
// 接线(构造): 注册平台模块 → createBus("Platform")(get-or-create, owner
// 线程 = 构造线程) → 逐事件声明(声明者自动获得发布 + 监听资格并直接获得
// 发布能力). 拆线(析构): 全部发布能力与所有权句柄先析构 → removeBus
// (总线析构兜底排空延迟环, 释放残余 thunk 与池化负载).
//
// 转投桥(fanout): 输入事件二选一映射到类型化事件(IsInterruptible), 其余
// 整包广播到 PlatformEvent; 全部经 emitDeferred 压入延迟环, 不调用任何
// 订阅者 —— drain 批次原子性与优先级分带顺序由队列保证, flushAll(唯一
// 释放点)在 InfraDriver::pollFrameInput 帧末统一放出.

#include <infra/platform/PlatformEventBus.hpp>

#include <infra/common/Exception.hpp>

#include <cstdio>

namespace infra {

PlatformEventBus::PlatformEventBus() {
    // 接线失败(分配异常)时回滚半成品: 丢弃全部句柄并移除总线, 再重抛;
    // 无异常构建下 catch 体为死代码.
    PICTOR_TRY {
        PlatformModule = EventHub::self().registerModule(ModuleName);
        Owner          = EventHub::self().createBus(
            BusTag, BusOptions{.ThreadSafe = false, .DeferredCapacity = 8192});

        KeyDownPub        = Owner.registerEvent<KeyDownEvent>(PlatformModule);
        KeyUpPub          = Owner.registerEvent<KeyUpEvent>(PlatformModule);
        TextInputPub      = Owner.registerEvent<TextInputEvent>(PlatformModule);
        TextEditingPub    = Owner.registerEvent<TextEditingEvent>(PlatformModule);
        PointerMovedPub   = Owner.registerEvent<PointerMovedEvent>(PlatformModule);
        PointerDownPub    = Owner.registerEvent<PointerDownEvent>(PlatformModule);
        PointerUpPub      = Owner.registerEvent<PointerUpEvent>(PlatformModule);
        PointerScrollPub  = Owner.registerEvent<PointerScrollEvent>(PlatformModule);
        TouchBeganPub     = Owner.registerEvent<TouchBeganEvent>(PlatformModule);
        TouchMovedPub     = Owner.registerEvent<TouchMovedEvent>(PlatformModule);
        TouchEndedPub     = Owner.registerEvent<TouchEndedEvent>(PlatformModule);
        TouchCancelledPub = Owner.registerEvent<TouchCancelledEvent>(PlatformModule);
        // 非输入整包广播: 略超 96B 内联阈值, 预分配事件池块(每块 8 槽).
        SystemPub = Owner.registerEvent<PlatformEvent>(
            PlatformModule, PoolOptions{.InitialChunks = 2});
    }
    PICTOR_CATCH_ALL {
        bool const WasValid = Owner.isValid();
        resetHandles();
        if (WasValid) {
            EventHub::self().removeBus(BusTag);
        }
        PICTOR_RETHROW;
    }
}

PlatformEventBus::~PlatformEventBus() {
    // 契约: 外部 SubscriptionHandle 已全部析构(引擎关闭先于平台关闭).
    // 先取有效性再拆句柄: resetHandles 会清空 Owner, 顺序颠倒则总线泄漏.
    bool const WasValid = Owner.isValid();
    resetHandles();
    if (WasValid) {
        EventHub::self().removeBus(BusTag);
    }
}

void PlatformEventBus::resetHandles() noexcept {
    KeyDownPub        = {};
    KeyUpPub          = {};
    TextInputPub      = {};
    TextEditingPub    = {};
    PointerMovedPub   = {};
    PointerDownPub    = {};
    PointerUpPub      = {};
    PointerScrollPub  = {};
    TouchBeganPub     = {};
    TouchMovedPub     = {};
    TouchEndedPub     = {};
    TouchCancelledPub = {};
    SystemPub         = {};
    Owner             = {};
}

void PlatformEventBus::fanout(PlatformEvent const& Event) noexcept {
    // 转投失败(负载拷贝构造异常)丢弃本事件, 其余事件继续; 与
    // executeDeferred 的"单任务异常吞掉并记录"同策略. 无异常构建下
    // catch 体为死代码.
    PICTOR_TRY {
        switch (Event.Type) {
            case EEventType::KeyDown:        KeyDownPub.emitDeferred(KeyDownEvent{Event});        break;
            case EEventType::KeyUp:          KeyUpPub.emitDeferred(KeyUpEvent{Event});            break;
            case EEventType::TextInput:      TextInputPub.emitDeferred(TextInputEvent{Event});    break;
            case EEventType::TextEditing:    TextEditingPub.emitDeferred(TextEditingEvent{Event}); break;
            case EEventType::PointerMoved:   PointerMovedPub.emitDeferred(PointerMovedEvent{Event}); break;
            case EEventType::PointerDown:    PointerDownPub.emitDeferred(PointerDownEvent{Event}); break;
            case EEventType::PointerUp:      PointerUpPub.emitDeferred(PointerUpEvent{Event});    break;
            case EEventType::PointerScroll:  PointerScrollPub.emitDeferred(PointerScrollEvent{Event}); break;
            case EEventType::TouchBegan:     TouchBeganPub.emitDeferred(TouchBeganEvent{Event});  break;
            case EEventType::TouchMoved:     TouchMovedPub.emitDeferred(TouchMovedEvent{Event});   break;
            case EEventType::TouchEnded:     TouchEndedPub.emitDeferred(TouchEndedEvent{Event});   break;
            case EEventType::TouchCancelled: TouchCancelledPub.emitDeferred(TouchCancelledEvent{Event}); break;
            // 应用/窗口/显示器/设备级(含 None): 整包广播, 不重复出现在输入类型中.
            default: SystemPub.emitDeferred(Event); break;
        }
    }
    PICTOR_CATCH_ALL {
        std::fprintf(stderr, "[platform] EventBus[%s]: 平台事件转投失败(type=%u), 已丢弃\n",
                     BusTag.data(), static_cast<uint16_t>(Event.Type));
    }
}

void PlatformEventBus::fanout(std::span<PlatformEvent const> Events) noexcept {
    for (PlatformEvent const& Event : Events) {
        fanout(Event);
    }
}

} // namespace infra
