// PlatformEvent.hpp — GenericApplication 统一事件词汇: 事件类型 / 负载 /
// 优先级带.
//
// 事件模型:
//   * 后端把原生事件翻译成本词汇后经 EventPoster 投递(线程安全);
//   * 前端队列负责时间戳(单调微秒)、全局递增序号与优先级分带;
//   * 引擎主循环 pump + drain 消费, drain 按优先级带输出 —— 系统事件
//     (生命周期/退出)绝不排在输入事件之后.
//
// 坐标约定: 全部为逻辑点(DIP). 窗口事件坐标是窗口本地坐标, 显示器事件
// 使用虚拟桌面坐标; 物理像素换算由后端在 dpiScale 处完成.

#pragma once

#include <infra/platform/PlatformTypes.hpp>

#include <cassert>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace infra {

// ============================ 事件类型 =====================================

/**
 * @brief 平台事件类型; 每 bit 对应事件过滤掩码中的一位.
 * @note 新增类型时保持 Count 为最后一个成员, 且总数 < 64(掩码位宽).
 */
enum class EEventType : uint16_t {
    None = 0,

    // ---- 应用级(优先级带 0) ----
    QuitRequested,   ///< 用户/系统请求退出
    AppActive,       ///< 应用进入前台
    AppInactive,     ///< 应用进入后台/失活
    AppSuspended,    ///< 系统挂起(移动端)
    AppResumed,      ///< 从挂起恢复(移动端)
    MemoryWarning,   ///< 系统低内存警告(移动端)

    // ---- 窗口级(优先级带 1) ----
    WindowCreated,            ///< 窗口创建完成(前端发出)
    WindowDestroyed,          ///< 窗口销毁完成(前端发出)
    WindowCloseRequested,     ///< 系统/用户请求关闭窗口
    WindowMoved,              ///< 窗口移动(Payload: WindowMovePayload)
    WindowResized,            ///< 逻辑尺寸变化(Payload: WindowSizePayload)
    WindowPixelSizeChanged,   ///< 物理像素尺寸变化(Payload: WindowSizePayload)
    WindowDpiChanged,         ///< DPI 缩放变化(Payload: WindowDpiPayload)
    WindowFocusGained,        ///< 获得键盘焦点
    WindowFocusLost,          ///< 失去键盘焦点
    WindowMinimized,          ///< 最小化
    WindowMaximized,          ///< 最大化
    WindowRestored,           ///< 从最小化/最大化恢复
    WindowShown,              ///< 显示(show/hide 事件, A 方案 §2.4)
    WindowHidden,             ///< 隐藏
    WindowEntered,            ///< 鼠标进入窗口
    WindowLeft,               ///< 鼠标离开窗口
    SafeAreaChanged,          ///< 安全区变化(Payload: SafeAreaPayload)
    KeyboardInsetsChanged,    ///< 软键盘遮挡变化(Payload: KeyboardInsetsPayload)
    DropBegin,                ///< 文件拖放开始(Payload: DropPayload)
    DropFile,                 ///< 文件拖放投递(Payload: DropPayload)
    DropText,                 ///< 文本拖放投递(Payload: DropPayload)
    DropEnd,                  ///< 文件拖放结束(Payload: DropPayload)

    // ---- 显示器级(优先级带 3) ----
    MonitorConnected,          ///< 显示器接入(Payload: MonitorPayload)
    MonitorDisconnected,       ///< 显示器移除, 旧句柄失效(Payload: MonitorPayload)
    MonitorPropertiesChanged,  ///< 显示器属性变化(Payload: MonitorPayload)

    // ---- 设备级(优先级带 3) ----
    DeviceConnected,           ///< 输入设备接入(Payload: DevicePayload)
    DeviceDisconnected,        ///< 输入设备移除(Payload: DevicePayload)
    FontDatabaseChanged,       ///< 系统字体库变更(安装/卸载字体, 无负载)

    // ---- 输入(优先级带 2; 原始事件, 语义归 Input 模块) ----
    KeyDown,         ///< 按键按下(Payload: KeyPayload)
    KeyUp,           ///< 按键抬起(Payload: KeyPayload)
    TextInput,       ///< 确认文本输入(Payload: TextPayload)
    TextEditing,     ///< IME 组合中文本(Payload: TextPayload, 含光标)
    PointerMoved,    ///< 指针移动(Payload: PointerMovePayload)
    PointerDown,     ///< 指针按键按下(Payload: PointerButtonPayload)
    PointerUp,       ///< 指针按键抬起(Payload: PointerButtonPayload)
    PointerScroll,   ///< 滚轮/滚动(Payload: PointerScrollPayload)
    TouchBegan,      ///< 触点落下(Payload: TouchPayload)
    TouchMoved,      ///< 触点移动(Payload: TouchPayload)
    TouchEnded,      ///< 触点抬起(Payload: TouchPayload)
    TouchCancelled,  ///< 触点流被系统手势抢走, 需回滚状态(Payload: TouchPayload)

    Count,
};

static_assert(static_cast<uint16_t>(EEventType::Count) < 64,
              "EEventType 数量须小于 64(事件过滤掩码位宽)");

/**
 * @brief 事件优先级带: 数值越小, drain 时越先输出.
 * @param Type 事件类型
 * @return 0=应用级, 1=窗口级, 2=输入, 3=显示器与设备
 */
[[nodiscard]] constexpr uint8_t eventPriorityBand(EEventType Type) noexcept {
    switch (Type) {
        // 带 0: 应用级(退出/生命周期/内存警告)
        case EEventType::QuitRequested:
        case EEventType::AppActive:
        case EEventType::AppInactive:
        case EEventType::AppSuspended:
        case EEventType::AppResumed:
        case EEventType::MemoryWarning:
            return 0;
        // 带 1: 窗口级(含安全区)
        case EEventType::WindowCreated:
        case EEventType::WindowDestroyed:
        case EEventType::WindowCloseRequested:
        case EEventType::WindowMoved:
        case EEventType::WindowResized:
        case EEventType::WindowPixelSizeChanged:
        case EEventType::WindowDpiChanged:
        case EEventType::WindowFocusGained:
        case EEventType::WindowFocusLost:
        case EEventType::WindowMinimized:
        case EEventType::WindowMaximized:
        case EEventType::WindowRestored:
        case EEventType::WindowShown:
        case EEventType::WindowHidden:
        case EEventType::WindowEntered:
        case EEventType::WindowLeft:
        case EEventType::SafeAreaChanged:
        case EEventType::KeyboardInsetsChanged:
        case EEventType::DropBegin:
        case EEventType::DropFile:
        case EEventType::DropText:
        case EEventType::DropEnd:
            return 1;
        // 带 2: 输入
        case EEventType::KeyDown:
        case EEventType::KeyUp:
        case EEventType::TextInput:
        case EEventType::TextEditing:
        case EEventType::PointerMoved:
        case EEventType::PointerDown:
        case EEventType::PointerUp:
        case EEventType::PointerScroll:
        case EEventType::TouchBegan:
        case EEventType::TouchMoved:
        case EEventType::TouchEnded:
        case EEventType::TouchCancelled:
            return 2;
        // 带 3: 显示器与设备
        default:
            return 3;
    }
}

/**
 * @brief 事件过滤掩码全开(不过滤任何事件类型).
 */
inline constexpr uint64_t EventFilterAll = ~0ull;

// ============================ 设备 =========================================

/**
 * @brief 输入设备种类.
 */
enum class EDeviceClass : uint8_t {
    Keyboard,
    Mouse,
    Pen,
    Touch,
    Gamepad,
    Other,
};

/**
 * @brief 指针来源种类(鼠标 / 笔 / 触摸, 多输入设备并存时区分来源).
 */
enum class EPointerKind : uint8_t {
    Mouse,
    Pen,
    Touch,
};

/**
 * @brief 输入设备信息(随 DeviceConnected / DeviceDisconnected 携带).
 */
struct DeviceInfo {
    DeviceId     Id{InvalidDevice};
    EDeviceClass Class{EDeviceClass::Other};
    std::string  Name;  ///< 设备可读名称(UTF-8, 可能为空)
};

// ============================ 负载 =========================================

/// 按键负载(KeyDown / KeyUp).
struct KeyPayload {
    DeviceId  Device{InvalidDevice};
    uint32_t  ScanCode{0};    ///< 物理键位(与键盘布局无关)
    uint32_t  KeyCode{0};     ///< 逻辑键位(受布局影响; 后端原始键码)
    EKey      Key{EKey::None}; ///< 平台无关逻辑键位(后端翻译; 引擎/游戏消费)
    uint16_t  Modifiers{0};   ///< 修饰键位掩码
    bool      Repeat{false};  ///< 是否为系统重复
};

/// 文本负载(TextInput / TextEditing); TextEditing 携带组合串与光标.
struct TextPayload {
    DeviceId   Device{InvalidDevice};
    std::string Text;
    int32_t     CursorStart{0};   ///< 组合串光标起点(字节偏移)
    int32_t     CursorLength{0};  ///< 组合串光标长度
};

/// 指针移动负载(PointerMoved); 坐标为窗口本地逻辑点.
struct PointerMovePayload {
    DeviceId     Device{InvalidDevice};
    EPointerKind Kind{EPointerKind::Mouse};
    float        X{0.0f};
    float        Y{0.0f};
    float        RelativeX{0.0f};  ///< 相对上一帧位移(逻辑点)
    float        RelativeY{0.0f};
    float        Pressure{0.0f};   ///< 压感(笔)或按键状态(鼠标), 0..1
};

/// 指针按键负载(PointerDown / PointerUp).
struct PointerButtonPayload {
    DeviceId     Device{InvalidDevice};
    EPointerKind Kind{EPointerKind::Mouse};
    float        X{0.0f};
    float        Y{0.0f};
    uint8_t      Button{0};     ///< 按键号(1=左键, 2=中键, 3=右键...)
    uint8_t      Clicks{1};     ///< 连击次数
    bool         Pressed{true}; ///< true=按下(PointerDown), false=抬起(PointerUp)
};

/// 滚轮负载(PointerScroll); ScrollX/ScrollY 为滚动量(逻辑点).
struct PointerScrollPayload {
    DeviceId Device{InvalidDevice};
    float    X{0.0f};
    float    Y{0.0f};
    float    ScrollX{0.0f};
    float    ScrollY{0.0f};
};

/// 触点负载(TouchBegan / TouchMoved / TouchEnded / TouchCancelled).
struct TouchPayload {
    DeviceId Device{InvalidDevice};
    int64_t  TouchId{0};        ///< 触点身份: 同一设备内跨帧稳定(手指跟踪)
    float    X{0.0f};           ///< 窗口本地逻辑点
    float    Y{0.0f};
    float    Pressure{0.0f};
};

/// 窗口移动负载(WindowMoved).
struct WindowMovePayload {
    int32_t X{0};
    int32_t Y{0};
};

/// 窗口尺寸负载(WindowResized / WindowPixelSizeChanged).
struct WindowSizePayload {
    int32_t Width{0};
    int32_t Height{0};
};

/// DPI 缩放负载(WindowDpiChanged).
struct WindowDpiPayload {
    float Scale{1.0f};
};

/// 安全区负载(SafeAreaChanged).
struct SafeAreaPayload {
    SafeAreaInsets Insets;
};

/// 软键盘遮挡负载(KeyboardInsetsChanged).
struct KeyboardInsetsPayload {
    KeyboardInsets Insets;
};

/// 文件拖放负载(DropBegin / DropFile / DropText / DropEnd).
struct DropPayload {
    std::vector<std::string> Files;   ///< DropFile: 文件路径列表
    std::string Text;                 ///< DropText: 文本内容
    float X{0};                       ///< 落点(窗口本地逻辑点)
    float Y{0};
};

/// 显示器负载(MonitorConnected / MonitorDisconnected / MonitorPropertiesChanged).
struct MonitorPayload {
    MonitorRef Monitor{InvalidMonitor};
};

/// 设备负载(DeviceConnected / DeviceDisconnected).
struct DevicePayload {
    DeviceInfo Info;
};

// ============================ 事件 =========================================

/**
 * @brief 平台事件: 统一词汇的载体, 值语义.
 * @note 负载为 std::variant(全部可平凡/无抛移动, 满足无锁队列要求);
 *       Stamp 为单调时钟微秒, Seq 为全局递增序号, 二者由前端队列在
 *       post 时填充, 投递方无需设置.
 */
struct PlatformEvent {
    using PayloadVariant = std::variant<
        std::monostate,         // None(退出/生命周期/焦点/最小化等无负载事件)
        KeyPayload,             // KeyDown / KeyUp
        TextPayload,            // TextInput / TextEditing
        PointerMovePayload,     // PointerMoved
        PointerButtonPayload,   // PointerDown / PointerUp
        PointerScrollPayload,   // PointerScroll
        TouchPayload,           // TouchBegan / TouchMoved / TouchEnded / TouchCancelled
        WindowMovePayload,      // WindowMoved
        WindowSizePayload,      // WindowResized / WindowPixelSizeChanged
        WindowDpiPayload,       // WindowDpiChanged
        SafeAreaPayload,        // SafeAreaChanged
        KeyboardInsetsPayload,  // KeyboardInsetsChanged
        DropPayload,            // DropBegin / DropFile / DropText / DropEnd
        MonitorPayload,         // MonitorConnected / MonitorDisconnected / MonitorPropertiesChanged
        DevicePayload           // DeviceConnected / DeviceDisconnected
    >;

    EEventType     Type{EEventType::None};
    EventStamp     Stamp{0};
    uint64_t       Seq{0};
    WindowRef      Window{InvalidWindow};  ///< 关联窗口; 应用/显示器/设备级事件为 InvalidWindow
    PayloadVariant Payload;

    /**
     * @brief 该事件是否携带输入数据(键盘/文本/指针/触摸).
     */
    [[nodiscard]] bool isInputEvent() const noexcept {
        switch (Type) {
            case EEventType::KeyDown:
            case EEventType::KeyUp:
            case EEventType::TextInput:
            case EEventType::TextEditing:
            case EEventType::PointerMoved:
            case EEventType::PointerDown:
            case EEventType::PointerUp:
            case EEventType::PointerScroll:
            case EEventType::TouchBegan:
            case EEventType::TouchMoved:
            case EEventType::TouchEnded:
            case EEventType::TouchCancelled:
                return true;
            default:
                return false;
        }
    }

    // ---- 类型化负载访问(仅当 Type 匹配时调用; debug 构建断言) ----

    /// @brief 按键负载(KeyDown / KeyUp).
    [[nodiscard]] KeyPayload const& key() const noexcept {
        assert(Type == EEventType::KeyDown || Type == EEventType::KeyUp);
        return std::get<KeyPayload>(Payload);
    }

    /// @brief 文本负载(TextInput / TextEditing).
    [[nodiscard]] TextPayload const& text() const noexcept {
        assert(Type == EEventType::TextInput || Type == EEventType::TextEditing);
        return std::get<TextPayload>(Payload);
    }

    /// @brief 指针移动负载(PointerMoved).
    [[nodiscard]] PointerMovePayload const& pointerMove() const noexcept {
        assert(Type == EEventType::PointerMoved);
        return std::get<PointerMovePayload>(Payload);
    }

    /// @brief 指针按键负载(PointerDown / PointerUp).
    [[nodiscard]] PointerButtonPayload const& pointerButton() const noexcept {
        assert(Type == EEventType::PointerDown || Type == EEventType::PointerUp);
        return std::get<PointerButtonPayload>(Payload);
    }

    /// @brief 滚轮负载(PointerScroll).
    [[nodiscard]] PointerScrollPayload const& pointerScroll() const noexcept {
        assert(Type == EEventType::PointerScroll);
        return std::get<PointerScrollPayload>(Payload);
    }

    /// @brief 触点负载(TouchBegan / TouchMoved / TouchEnded / TouchCancelled).
    [[nodiscard]] TouchPayload const& touch() const noexcept {
        assert(Type == EEventType::TouchBegan || Type == EEventType::TouchMoved ||
               Type == EEventType::TouchEnded || Type == EEventType::TouchCancelled);
        return std::get<TouchPayload>(Payload);
    }

    /// @brief 窗口移动负载(WindowMoved).
    [[nodiscard]] WindowMovePayload const& windowMove() const noexcept {
        assert(Type == EEventType::WindowMoved);
        return std::get<WindowMovePayload>(Payload);
    }

    /// @brief 窗口尺寸负载(WindowResized / WindowPixelSizeChanged).
    [[nodiscard]] WindowSizePayload const& windowSize() const noexcept {
        assert(Type == EEventType::WindowResized || Type == EEventType::WindowPixelSizeChanged);
        return std::get<WindowSizePayload>(Payload);
    }

    /// @brief DPI 缩放负载(WindowDpiChanged).
    [[nodiscard]] WindowDpiPayload const& windowDpi() const noexcept {
        assert(Type == EEventType::WindowDpiChanged);
        return std::get<WindowDpiPayload>(Payload);
    }

    /// @brief 安全区负载(SafeAreaChanged).
    [[nodiscard]] SafeAreaPayload const& safeArea() const noexcept {
        assert(Type == EEventType::SafeAreaChanged);
        return std::get<SafeAreaPayload>(Payload);
    }

    /// @brief 软键盘遮挡负载(KeyboardInsetsChanged).
    [[nodiscard]] KeyboardInsetsPayload const& keyboardInsets() const noexcept {
        assert(Type == EEventType::KeyboardInsetsChanged);
        return std::get<KeyboardInsetsPayload>(Payload);
    }

    /// @brief 文件拖放负载(Drop*).
    [[nodiscard]] DropPayload const& drop() const noexcept {
        assert(Type == EEventType::DropBegin || Type == EEventType::DropFile ||
               Type == EEventType::DropText || Type == EEventType::DropEnd);
        return std::get<DropPayload>(Payload);
    }

    /// @brief 显示器负载(MonitorConnected / MonitorDisconnected / MonitorPropertiesChanged).
    [[nodiscard]] MonitorPayload const& monitor() const noexcept {
        assert(Type == EEventType::MonitorConnected || Type == EEventType::MonitorDisconnected ||
               Type == EEventType::MonitorPropertiesChanged);
        return std::get<MonitorPayload>(Payload);
    }

    /// @brief 设备负载(DeviceConnected / DeviceDisconnected).
    [[nodiscard]] DevicePayload const& device() const noexcept {
        assert(Type == EEventType::DeviceConnected || Type == EEventType::DeviceDisconnected);
        return std::get<DevicePayload>(Payload);
    }
};

} // namespace infra
