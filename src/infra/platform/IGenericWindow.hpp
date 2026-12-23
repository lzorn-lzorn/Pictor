// IGenericWindow.hpp — 窗口对象接口(A 方案 §2).
//
// GenericWindow 是前端窗口对象(平台无关): 封装后端窗口 token 之上的全部
// 窗口通用机制 —— 状态机 / 层级与 Z 序 / 焦点与激活 / 关系(父子·持有) /
// Surface 生命周期 / 跨线程命令队列 / 窗口间消息。UI 层(caelum UIWindow)
// 只保留 schema 机制与 UI 语义。
//
// 线程契约: 除 postCommand(任意线程)与 presentSurface(渲染线程)外,
// 全部调用须在主线程; 窗口对象指针不跨线程。

#pragma once
#include <infra/common/Export.hpp>

#include <infra/math/Geometry.hpp>
#include <infra/platform/ISurfaceManager.hpp>

#include <bitset>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace infra {

// ---- 跨线程窗口命令(冷路径; 类型化变体) ----
struct WindowCommand {
    enum class EKind : uint8_t {
        SetTitle, SetBounds, Show, Hide, Minimize, Maximize, Restore, Raise,
        SetLayer, SetZOrder, Destroy, Publish, Send,
    };
    WindowRef Target{0xFFFFFFFFu};   ///< 目标窗口(postCommand 时填充)
    EKind Kind{EKind::Show};
    std::string A;       // SetTitle: 标题; Publish/Send: payload
    std::string B;       // Publish: topic; Send: 目标 key
    Rectangle Rect{};    // SetBounds
    int32_t I32{0};      // SetZOrder
    EWindowLayer Layer{EWindowLayer::Normal};   // SetLayer
};

// ---- 窗口级消息(窗口间通信) ----
struct WindowMessage {
    std::string Topic;
    std::string Payload;
    uint32_t Sender{0xFFFFFFFFu};
};

// ---- 窗口级事件(GenericWindow 事件回调; 与 PlatformEvent 一一对应) ----

/**
 * @brief 窗口级事件: 窗口对象的回调事件(引擎上层据此映射到 schema
 *        "events" 处理器; 平台事件经窗口管理器翻译后派发).
 * @note MoveBegin/MoveEnd/ResizeBegin/ResizeEnd 为前端合成: Begin 在首个
 *       Moved/Resized 事件时派发, End 在帧末 finalizeWindowMotion 对
 *       本帧无后续移动/缩放事件的窗口派发.
 */
enum class EGenericWindowEvent : uint8_t {
    Opened,          ///< 窗口创建完成(on_open)
    CloseRequested,  ///< 系统/用户请求关闭(on_close; CloseHandler 可否决)
    Closed,          ///< 关闭完成, 即将销毁
    FocusGained,     ///< 获得键盘焦点(on_focus)
    FocusLost,       ///< 失去键盘焦点(on_blur)
    Resized,         ///< 逻辑尺寸变化(on_resize; Data.Bounds 为新几何)
    Moved,           ///< 窗口移动(on_move; Data.Bounds 为新几何)
    DropFile,        ///< 文件拖放投递(on_drop_file; Data.Files)
    Shown,           ///< 显示
    Hidden,          ///< 隐藏
    Minimized,       ///< 最小化
    Maximized,       ///< 最大化
    Restored,        ///< 从最小化/最大化恢复
    Destroyed,       ///< 销毁完成(on_destroy)
    Entered,         ///< 鼠标进入窗口
    Left,            ///< 鼠标离开窗口
    FullscreenChange,///< 全屏状态变化
    DpiChanged,      ///< DPI 缩放变化(Data.DpiScale)
    PixelSizeChanged,///< 物理像素尺寸变化(Data.PixelWidth/Height)
    SafeAreaChanged, ///< 安全区变化(Data.Insets)
    KeyboardInsetsChanged, ///< 软键盘遮挡变化(Data.Insets)
    MoveBegin,       ///< 交互式移动开始(前端合成)
    MoveEnd,         ///< 交互式移动结束(帧末合成)
    ResizeBegin,     ///< 交互式缩放开始(前端合成)
    ResizeEnd,       ///< 交互式缩放结束(帧末合成)
};

/**
 * @brief 窗口事件负载.
 */
struct WindowEventData {
    EGenericWindowEvent Event{EGenericWindowEvent::Opened};
    Rectangle Bounds{};                 ///< Moved/Resized 时的新几何
    std::vector<std::string> Files;     ///< DropFile: 文件路径列表
    float DpiScale{1.0f};               ///< DpiChanged: 新缩放
    uint32_t PixelWidth{0};             ///< PixelSizeChanged: 物理像素宽
    uint32_t PixelHeight{0};            ///< PixelSizeChanged: 物理像素高
    SafeAreaInsets Insets{};            ///< SafeAreaChanged/KeyboardInsetsChanged
};

/**
 * @brief 窗口属性快照(与 WindowDescriptor 的外观/行为字段对应;
 *        setter 逐项修改, 本结构一次性读取).
 * @note 属性按位集存储: 每个属性占 1 bit(std::bitset), 经位运算
 *        (test/set/operator[])读写; get/set 为具名糖.
 */
struct WindowAttributes {
    /// @brief 属性位索引(与 bitset 位序一致; Count = 位集宽度).
    enum EBit : uint8_t {
        Resizable,      ///< 是否允许用户调整尺寸
        Minimizable,    ///< 是否有最小化按钮(行为策略)
        Maximizable,    ///< 是否有最大化按钮(行为策略)
        Closable,       ///< 是否可关闭(关闭请求被拒绝)
        Decorated,      ///< 是否带系统边框与标题栏
        Transparent,    ///< 是否透明窗口(仅创建期可生效)
        Focusable,      ///< 是否可获得焦点
        Modal,          ///< 是否模态窗口
        Moveable,       ///< 是否允许交互式拖动
        Active,         ///< 是否接受事件(命中测试过滤)
        AlwaysOnTop,    ///< 是否置顶
        Fullscreen,     ///< 是否全屏(运行时状态, 由查询填充)
        MouseGrab,      ///< 鼠标钳制在窗口内
        KeyboardGrab,   ///< 键盘独占
        RelativeMouse,  ///< 相对鼠标模式(隐藏光标+连续位移)
        NoActivate,     ///< 接收输入但不激活(工具面板语义)
        ClickThrough,   ///< 点击穿透(命中测试跳过, 事件落到下层)
        DarkTitlebar,   ///< 深色标题栏(平台尽力实现)
        Count,          ///< 属性总数
    };
    static constexpr size_t BitCount = static_cast<size_t>(EBit::Count);
    std::bitset<BitCount> Bits{};   ///< 属性位集(每属性 1 bit)

    /// @brief 读取属性位(位运算: Bits.test).
    [[nodiscard]] bool get(EBit Bit) const noexcept {
        return Bits.test(static_cast<size_t>(Bit));
    }
    /// @brief 写属性位(位运算: Bits.set).
    void set(EBit Bit, bool Value) noexcept {
        Bits.set(static_cast<size_t>(Bit), Value);
    }
};

// 窗口对象接口.
class IGenericWindow
{
public:
    virtual ~IGenericWindow() = default;

    // ---- 身份与关系 ----
    [[nodiscard]] virtual WindowRef ref() const noexcept = 0;
    [[nodiscard]] virtual EWindowRelationship relationship() const noexcept = 0;
    [[nodiscard]] virtual WindowRef parentRef() const noexcept = 0;

    // ---- 状态机与生命周期 ----
    [[nodiscard]] virtual EGenericWindowState state() const noexcept = 0;
    [[nodiscard]] virtual bool requestClose() noexcept = 0;
    virtual void destroy() noexcept = 0;

    // ---- 层级管理 ----
    virtual void setLayer(EWindowLayer Layer) noexcept = 0;
    [[nodiscard]] virtual EWindowLayer layer() const noexcept = 0;
    virtual void setZOrder(int32_t ZOrder) noexcept = 0;
    [[nodiscard]] virtual int32_t zOrder() const noexcept = 0;
    virtual void setAlwaysOnTop(bool Value) noexcept = 0;
    [[nodiscard]] virtual bool raise() noexcept = 0;

    // ---- 焦点与激活 ----
    [[nodiscard]] virtual bool isFocused() const noexcept = 0;
    virtual void requestActivation(bool UserGesture) noexcept = 0;
    virtual void setFocusPolicy(EFocusPolicy Value) noexcept = 0;

    // ---- 窗口属性(基础能力; 全部主线程, 见文件头线程契约) ----
    virtual void setTitle(std::string_view Title) noexcept = 0;
    virtual void setBounds(Rectangle Bounds) noexcept = 0;
    virtual void setPosition(int32_t X, int32_t Y) noexcept = 0;
    virtual void setSize(uint32_t Width, uint32_t Height) noexcept = 0;
    virtual void setMinimumSize(uint32_t Width, uint32_t Height) noexcept = 0;
    virtual void setMaximumSize(uint32_t Width, uint32_t Height) noexcept = 0;
    virtual void setResizable(bool Value) noexcept = 0;
    virtual void setMinimizable(bool Value) noexcept = 0;
    virtual void setMaximizable(bool Value) noexcept = 0;
    virtual void setClosable(bool Value) noexcept = 0;
    virtual void setDecorated(bool Value) noexcept = 0;
    /// @brief 透明窗口(仅创建期可生效; 已创建窗口的修改被后端拒绝).
    virtual void setTransparent(bool Value) noexcept = 0;
    virtual void setFocusable(bool Value) noexcept = 0;
    virtual void setModal(bool Value) noexcept = 0;
    virtual void setMoveable(bool Value) noexcept = 0;
    virtual void setActive(bool Value) noexcept = 0;
    /// @brief 显示/隐藏(setVisible(true) == show, false == hide).
    virtual void setVisible(bool Value) noexcept = 0;
    /// @brief 全屏开关(true = Borderless 全屏, false = 窗口化).
    virtual void setFullscreen(bool Value) noexcept = 0;
    /// @brief 属性快照(一次性读取全部外观/行为属性位).
    [[nodiscard]] virtual WindowAttributes attributes() const noexcept = 0;

    // ---- 窗口属性(数据型, 不进位集) ----

    /// @brief 窗口不透明度(0..1; 与 transparent 的像素 alpha 不同, 为整窗合成 alpha).
    virtual void setOpacity(float Value) noexcept = 0;
    [[nodiscard]] virtual float opacity() const noexcept = 0;
    /// @brief 宽高比约束(min/max; 0 = 不限).
    virtual void setAspectRatio(float Min, float Max) noexcept = 0;
    [[nodiscard]] virtual std::pair<float, float> aspectRatio() const noexcept = 0;
    /// @brief 窗口图标(RGBA8 像素; 冷路径, 后端拷贝后可释放调用方数据).
    virtual void setWindowIcon(uint32_t Width, uint32_t Height,
                               std::span<uint8_t const> Rgba) noexcept = 0;
    /// @brief 不规则形状窗口(alpha 遮罩; 要求透明窗口; 冷路径).
    virtual void setWindowShape(uint32_t Width, uint32_t Height,
                                std::span<uint8_t const> Alpha) noexcept = 0;
    /// @brief 任务栏进度(0..1; <0 清除; 平台尽力实现).
    virtual void setTaskbarProgress(float Progress) noexcept = 0;

    // ---- 输入抓取/光标限制(游戏/编辑器常用) ----

    /// @brief 鼠标钳制在窗口内.
    virtual void setMouseGrab(bool Value) noexcept = 0;
    /// @brief 键盘独占(输入不被其他窗口接收).
    virtual void setKeyboardGrab(bool Value) noexcept = 0;
    /// @brief 相对鼠标模式(隐藏光标 + 连续位移).
    virtual void setRelativeMouseMode(bool Value) noexcept = 0;
    /// @brief 光标限制在窗口内某矩形(窗口本地坐标; W/H == 0 解除).
    virtual void setMouseRect(int32_t X, int32_t Y, uint32_t Width, uint32_t Height) noexcept = 0;

    // ---- 面板/穿透/外观(前端策略始终生效; 视觉由平台尽力实现) ----

    /// @brief 不激活面板: 接收输入但不激活(工具面板/屏幕键盘语义).
    virtual void setNoActivate(bool Value) noexcept = 0;
    /// @brief 点击穿透: 命中测试跳过本窗口, 事件落到下层窗口.
    virtual void setClickThrough(bool Value) noexcept = 0;
    /// @brief 深色标题栏(平台尽力实现; 无能力时仅记录属性).
    virtual void setDarkTitlebar(bool Value) noexcept = 0;

    // ---- 命中测试区域 ----

    /// @brief 窗口整体是否可命中(命中测试过滤; 与 hittest-area 协同).
    virtual void setHitTestable(bool Value) noexcept = 0;
    /// @brief 命中测试区域(窗口本地坐标): 哪些区域可拖动整窗、哪些是
    ///        resize 边框带; 未设置 = 整个窗口 Normal.
    virtual void setHitTestArea(WindowHitTestArea Area) noexcept = 0;
    [[nodiscard]] virtual WindowHitTestArea const& hitTestArea() const noexcept = 0;

    // ---- 显示器 ----

    /// @brief 把窗口移动到指定显示器(保持尺寸; 定位到工作区左上角).
    virtual void setMonitor(MonitorRef Monitor) noexcept = 0;

    // ---- 窗口级事件 ----
    using WindowEventHandler = std::function<void(WindowEventData const&)>;
    /// @brief 设置窗口级事件回调(替换旧回调; 空回调注销).
    virtual void setWindowEventHandler(WindowEventHandler Handler) = 0;

    // ---- 子窗口/被持有窗口(关系在创建参数中确定; 列表按创建序) ----
    /// @brief 本窗口的 Child 关系窗口(由窗口管理器维护).
    [[nodiscard]] virtual std::span<IGenericWindow* const> children() const noexcept = 0;
    /// @brief 本窗口的 Owned 关系窗口(由窗口管理器维护).
    [[nodiscard]] virtual std::span<IGenericWindow* const> ownedWindows() const noexcept = 0;
    /// @brief 子窗口缺省相对坐标(相对本窗口左上角; 创建新 Child 时消费).
    virtual void setChildDefaultPosition(int32_t X, int32_t Y) noexcept = 0;
    /// @brief 被持有窗口缺省相对坐标(创建新 Owned 时消费).
    virtual void setOwnedDefaultPosition(int32_t X, int32_t Y) noexcept = 0;
    /// @brief 子窗口缺省布局(创建新 Child 且未显式给位置时消费).
    virtual void setChildrenLayout(EChildrenLayout Layout) noexcept = 0;
    [[nodiscard]] virtual EChildrenLayout childrenLayout() const noexcept = 0;

    // ---- Surface 封装(窗口拥有呈现面生命周期) ----
    [[nodiscard]] virtual SurfaceRef createSurface(SurfaceDescriptor const& Desc) noexcept = 0;
    virtual void destroySurface() noexcept = 0;
    [[nodiscard]] virtual bool presentSurface() noexcept = 0;
    [[nodiscard]] virtual SurfaceInfo surfaceInfo() const noexcept = 0;

    // ---- 窗口间通信 ----
    virtual void publish(std::string_view Topic, std::string Payload) noexcept = 0;
    virtual void send(WindowRef Target, std::string Payload) noexcept = 0;
    using MessageHandler = std::function<void(WindowMessage const&)>;
    virtual void setMessageHandler(MessageHandler Handler) = 0;

    // ---- 关闭否决(处理器返回 false 阻止关闭; 缺省放行) ----
    using CloseHandler = std::function<bool()>;
    virtual void setCloseHandler(CloseHandler Handler) = 0;

    // ---- 多线程与异步 ----
    [[nodiscard]] virtual bool postCommand(WindowCommand Command) noexcept = 0;

    // ---- 状态快照与原生句柄 ----
    [[nodiscard]] virtual WindowState stateSnapshot() const noexcept = 0;
    [[nodiscard]] virtual NativeWindowHandle nativeHandle() const noexcept = 0;
};

} // namespace infra
