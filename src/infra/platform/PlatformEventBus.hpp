// PlatformEventBus.hpp — 平台事件总线接入(方案 B): 类型化输入事件 +
// 非输入整包广播, 同驻 "Platform" 总线.
//
// 双段模型(EventQueue 收件 + EventBus 扇出, 各自保留原职责):
//   段一 EventQueue(任意线程收件): 后端翻译 → post(Stamp/Seq 中心填充) →
//         主线程 drain(过滤掩码 + 优先级分带: 应用 > 窗口 > 输入 > 设备).
//   段二 EventBus(owner 线程扇出): drain 视图 → PlatformEventBus::fanout
//         (转投, emitDeferred) → flushAll(唯一释放点, InfraDriver 帧末调用)
//         → 订阅者(引擎 Input / UI 路由 / 观测者, 经 BusView 只读).
//
// 事件形态(二选一, 不重复):
//   * 输入类(12 种)→ 类型化事件, IsInterruptible = true —— 具备发布资格的
//     订阅者可消费(void(const E&, bool& Consumed), 置位即截断后续扇出);
//   * 应用/窗口/显示器/设备类 → PlatformEvent 整包广播(非中断).
//
// 权限模型:
//   * 总线 owner = 平台模块(Infra.Platform); 发布能力仅平台内部持有;
//   * 引擎/UI 经 EventHub::acquireBusView(BusTag) 取得只读视图, 只能订阅;
//   * 可消费形态要求发布资格 —— UI 路由层经 grantPublisher 显式取得
//     (消费权随发布资格); 合成事件(模拟输入/测试注入)仍走
//     IEventSource::post, 与原生事件同路, 不得直接经总线发布.
//
// 线程契约: 构造(接线)与 fanout/flush 均在总线 owner 线程(平台主线程);
// 全部声明在初始化期一次性完成, 运行期不增删槽位; 过滤掩码在队列 drain
// 生效, 总线订阅者只见未被过滤的事件.

#pragma once

#include <infra/eventbus/EventHub.hpp>
#include <infra/platform/PlatformEvent.hpp>

#include <span>
#include <string_view>

namespace infra {

// ============================ 类型化输入事件 ================================
// 总线形态的平台输入事件: 负载与 PlatformEvent 同词汇(KeyPayload 等),
// Window / Stamp / Seq 原样透传; 全部 < 96B, 总线内联零分配.

/// @brief 输入事件公共基座(非虚聚合基类, 满足 event concept).
struct PlatformInputEventBase {
    WindowRef  Window{InvalidWindow};
    EventStamp Stamp{0};
    uint64_t   Seq{0};
};

/// @brief 按键按下(KeyDown).
struct KeyDownEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    KeyPayload Payload{};
    KeyDownEvent() = default;
    explicit KeyDownEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.key()) {}
};

/// @brief 按键抬起(KeyUp).
struct KeyUpEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    KeyPayload Payload{};
    KeyUpEvent() = default;
    explicit KeyUpEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.key()) {}
};

/// @brief 确认文本输入(TextInput).
struct TextInputEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    TextPayload Payload{};
    TextInputEvent() = default;
    explicit TextInputEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.text()) {}
};

/// @brief IME 组合中文本(TextEditing, 含光标).
struct TextEditingEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    TextPayload Payload{};
    TextEditingEvent() = default;
    explicit TextEditingEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.text()) {}
};

/// @brief 指针移动(PointerMoved).
struct PointerMovedEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    PointerMovePayload Payload{};
    PointerMovedEvent() = default;
    explicit PointerMovedEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.pointerMove()) {}
};

/// @brief 指针按键按下(PointerDown).
struct PointerDownEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    PointerButtonPayload Payload{};
    PointerDownEvent() = default;
    explicit PointerDownEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.pointerButton()) {}
};

/// @brief 指针按键抬起(PointerUp).
struct PointerUpEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    PointerButtonPayload Payload{};
    PointerUpEvent() = default;
    explicit PointerUpEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.pointerButton()) {}
};

/// @brief 滚轮/滚动(PointerScroll).
struct PointerScrollEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    PointerScrollPayload Payload{};
    PointerScrollEvent() = default;
    explicit PointerScrollEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.pointerScroll()) {}
};

/// @brief 触点落下(TouchBegan).
struct TouchBeganEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    TouchPayload Payload{};
    TouchBeganEvent() = default;
    explicit TouchBeganEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.touch()) {}
};

/// @brief 触点移动(TouchMoved).
struct TouchMovedEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    TouchPayload Payload{};
    TouchMovedEvent() = default;
    explicit TouchMovedEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.touch()) {}
};

/// @brief 触点抬起(TouchEnded).
struct TouchEndedEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    TouchPayload Payload{};
    TouchEndedEvent() = default;
    explicit TouchEndedEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.touch()) {}
};

/// @brief 触点流被系统手势抢走(TouchCancelled, 需回滚状态).
struct TouchCancelledEvent : PlatformInputEventBase {
    static constexpr bool IsInterruptible = true;
    TouchPayload Payload{};
    TouchCancelledEvent() = default;
    explicit TouchCancelledEvent(PlatformEvent const& Event) noexcept
        : PlatformInputEventBase{Event.Window, Event.Stamp, Event.Seq},
          Payload(Event.touch()) {}
};

// 编译期契约: 全部总线事件(含整包 PlatformEvent)满足 event concept.
namespace platformbus_impl {
template <class... Events>
inline constexpr bool AllAreEvents = (event<Events> && ...);
} // namespace platformbus_impl

static_assert(platformbus_impl::AllAreEvents<
                  KeyDownEvent, KeyUpEvent, TextInputEvent, TextEditingEvent,
                  PointerMovedEvent, PointerDownEvent, PointerUpEvent,
                  PointerScrollEvent, TouchBeganEvent, TouchMovedEvent,
                  TouchEndedEvent, TouchCancelledEvent, PlatformEvent>,
              "平台总线事件须满足 event concept(nothrow 移动 / 非多态 / ≤1024B)");

// ============================ 总线接入 ======================================

/**
 * @brief 平台事件总线接入: 总线接线 + 转投桥 + 发布资格授予.
 *
 * 生命周期与 GenericApplication 绑定: 平台初始化(init)时构造, 关闭
 * (shutdown)时析构并移除总线; 全部接线在初始化期、owner 线程完成.
 *
 * 拆除契约: 析构前外部 SubscriptionHandle 须全部析构(引擎关闭先于平台
 * 关闭); 总线析构兜底排空延迟环, 释放残余回调 thunk 与池化负载.
 */
class PlatformEventBus {
public:
    static constexpr std::string_view BusTag{"Platform"};
    static constexpr std::string_view ModuleName{"Infra.Platform"};

    /// @brief 接线: createBus + 全部事件声明(owner 线程 = 构造线程).
    PlatformEventBus();

    /// @brief 句柄析构 → removeBus(契约: 外部订阅句柄须先析构).
    ~PlatformEventBus();

    PlatformEventBus(PlatformEventBus const&)            = delete;
    PlatformEventBus& operator=(PlatformEventBus const&) = delete;

    /**
     * @brief 转投桥: drain 视图逐事件转投到总线延迟环(owner 线程).
     * @note emitDeferred 语义: 不调用任何订阅者, flushAll 时才放出 ——
     *       drain 批次原子性与优先级分带顺序由此保持; 单事件转投失败
     *       (构造异常)丢弃并记录, 其余事件继续.
     */
    void fanout(PlatformEvent const& Event) noexcept;
    void fanout(std::span<PlatformEvent const> Events) noexcept;

    /// @brief 总线只读视图(订阅入口; 无发布/声明入口).
    [[nodiscard]] BusView view() const noexcept { return Owner.view(); }

    /**
     * @brief 授予发布资格(可消费形态的消费权随发布资格).
     * @note 仅 UI 路由层等需要"中止输入扇出"的模块使用; 合成事件注入
     *       仍走 IEventSource::post, 不经总线发布.
     */
    template <event E>
    [[nodiscard]] PublishHandle<E> grantPublisher(ModuleId M) {
        return Owner.grantPublisher<E>(M);
    }

    /// @brief 撤销发布资格(旧 PublishHandle 在 Debug 构建被断言拦截).
    template <event E>
    void revokePublisher(ModuleId M) {
        Owner.revokePublisher<E>(M);
    }

    /// @brief 内省快照(调试面板/日志): 事件名 / 发布者 / 监听者 / 池水位.
    [[nodiscard]] BusDebugInfo dump() const { return EventHub::self().dump(BusTag); }

    /// @brief 平台模块身份(资格注册主体).
    [[nodiscard]] ModuleId moduleId() const noexcept { return PlatformModule; }

    /// @brief 接线是否完成(总线已创建).
    [[nodiscard]] bool isValid() const noexcept { return Owner.isValid(); }

private:
    void resetHandles() noexcept;

    BusOwner Owner;
    ModuleId PlatformModule{};
    // —— 发布能力(仅平台内部持有; 声明顺序即事件注册顺序) ——
    PublishHandle<KeyDownEvent>        KeyDownPub;
    PublishHandle<KeyUpEvent>          KeyUpPub;
    PublishHandle<TextInputEvent>      TextInputPub;
    PublishHandle<TextEditingEvent>    TextEditingPub;
    PublishHandle<PointerMovedEvent>   PointerMovedPub;
    PublishHandle<PointerDownEvent>    PointerDownPub;
    PublishHandle<PointerUpEvent>      PointerUpPub;
    PublishHandle<PointerScrollEvent>  PointerScrollPub;
    PublishHandle<TouchBeganEvent>     TouchBeganPub;
    PublishHandle<TouchMovedEvent>     TouchMovedPub;
    PublishHandle<TouchEndedEvent>     TouchEndedPub;
    PublishHandle<TouchCancelledEvent> TouchCancelledPub;
    PublishHandle<PlatformEvent>       SystemPub;   // 非输入整包广播
};

} // namespace infra
