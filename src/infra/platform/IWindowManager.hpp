#pragma once

#include <infra/math/Geometry.hpp>
#include <infra/platform/PlatformEvent.hpp>
#include <infra/platform/PlatformTypes.hpp>

#include <span>
#include <string_view>

namespace infra {

class IGenericWindow;   // 完整定义见 IGenericWindow.hpp

// ============================ 描述与状态 ===================================

/**
 * @brief 全屏模式.
 */
enum class EFullscreenMode : uint8_t {
    Windowed,   ///< 窗口化
    Borderless, ///< 无边框窗口(桌面即"无边框全屏")
    Exclusive,  ///< 独占全屏(直接翻转, 桌面端)
};

/**
 * @brief 窗口创建参数.
 * @note 坐标/尺寸均为逻辑点; Bounds 的位置语义见 UseDefaultPosition.
 *       外观/行为属性(Resizable 等)创建期生效, 运行时可经 IWindowManager /
 *       IGenericWindow 的对应 setter 修改; Transparent 仅创建期可设.
 */
struct WindowDescriptor {
    std::string Title{"Pictor"};
    Rectangle   Bounds{0, 0, 1280, 720};   ///< 初始位置与逻辑尺寸
    MonitorRef  Monitor{InvalidMonitor};   ///< 目标显示器; InvalidMonitor = 主显示器
    uint32_t    MinWidth{0};               ///< 0 = 不限
    uint32_t    MinHeight{0};              ///< 0 = 不限
    uint32_t    MaxWidth{0};               ///< 0 = 不限
    uint32_t    MaxHeight{0};              ///< 0 = 不限
    float       Opacity{1.0f};             ///< 窗口不透明度(0..1)
    float       MinAspect{0.0f};           ///< 最小宽高比; 0 = 不限
    float       MaxAspect{0.0f};           ///< 最大宽高比; 0 = 不限
    EWindowType WindowType{EWindowType::Normal}; ///< 窗口类型(Popup/Tooltip 映射原生弹层)
    // ---- 外观与行为 ----
    bool        Resizable{true};           ///< 是否允许用户调整尺寸
    bool        Minimizable{true};         ///< 是否有最小化按钮(行为策略始终生效)
    bool        Maximizable{true};         ///< 是否有最大化按钮(行为策略始终生效)
    bool        Closable{true};            ///< 是否有关闭按钮(close 请求被拒绝)
    bool        Decorated{true};           ///< 是否带系统边框; Borderless 为兼容别名
    bool        Borderless{false};         ///< 无边框(与 !Decorated 等效, 任一成立即无边框)
    bool        Transparent{false};        ///< 透明窗口(仅创建期生效)
    bool        Focusable{true};           ///< 是否可获得焦点
    bool        Modal{false};              ///< 模态窗口(强制焦点并阻塞其他窗口)
    bool        Moveable{false};           ///< 是否允许交互式拖动(beginInteractiveMove)
    bool        Active{true};              ///< 是否接受事件(命中测试过滤)
    bool        AlwaysOnTop{false};
    bool        InitiallyHidden{false};
    bool        HighDpi{true};
    bool        UseDefaultPosition{true};  ///< true=由系统/父窗口布局决定位置, 忽略 Bounds.X/Y
    // ---- 多窗口关系与层级(A 方案 §4) ----
    WindowRef   Parent{InvalidWindow};     ///< Child/Owned 的宿主
    EWindowRelationship Relationship{EWindowRelationship::Top};
    EWindowLayer Layer{EWindowLayer::Normal};
    int32_t      ZOrder{0};
    EActivationPolicy ActivationPolicy{EActivationPolicy::Auto};
    bool         HitTestable{true};
    // ---- 子窗口布局(作为父窗口的属性; 创建 Child/Owned 且未显式给位置时消费) ----
    Vec2i        ChildDefaultPosition{};   ///< 子窗口创建时的相对坐标(相对父窗口左上角)
    Vec2i        OwnedDefaultPosition{};   ///< 被持有窗口创建时的相对坐标
    EChildrenLayout ChildrenLayout{EChildrenLayout::DontCare};
};

/**
 * @brief 窗口运行时状态快照(一次取齐; 坐标为逻辑点, 像素尺寸单独给出).
 */
struct WindowState {
    Rectangle  Bounds{};
    uint32_t   PixelWidth{0};   ///< 物理像素宽(高 DPI 下 != Bounds.Width)
    uint32_t   PixelHeight{0};
    float      DpiScale{1.0f};  ///< 当前显示器缩放
    bool       Visible{false};
    bool       Focused{false};
    bool       Minimized{false};
    bool       Maximized{false};
    bool       Fullscreen{false};
};

// ============================ 接口 =========================================

/**
 * @brief 窗口管理器: 窗口生命周期、属性命令、状态查询与原生句柄交接.
 * @note 线程契约: 全部调用(除标注外)须在主线程; 失败以 EStatus + getLastError() 表达.
 */
class IWindowManager {
public:
    virtual ~IWindowManager() = default;

    // ---- 生命周期 ----

    /**
     * @brief 创建窗口.
     * @param Desc 创建参数(Min/Max 同非零时须 Min <= Max, 尺寸须为正).
     * @return 新窗口句柄; 失败返回 InvalidWindow 并设置 getLastError.
     */
    [[nodiscard]] virtual WindowRef createWindow(WindowDescriptor const& Desc) noexcept = 0;

    /**
     * @brief 销毁窗口; 发出 WindowDestroyed 事件, 句柄立即失效.
     * @param Window 窗口句柄
     * @return 销毁成功返回 true; 句柄无效返回 false.
     */
    virtual bool destroyWindow(WindowRef Window) noexcept = 0;

    /**
     * @brief 句柄是否仍有效.
     * @param Window 窗口句柄
     */
    [[nodiscard]] virtual bool isWindowValid(WindowRef Window) const noexcept = 0;

    // ---- 属性命令(即时生效, 不阻塞) ----

    /// @brief 设置窗口标题(UTF-8).
    virtual bool setTitle(WindowRef Window, std::string_view Title) noexcept = 0;

    /// @brief 设置窗口位置与尺寸(逻辑点; 桌面端).
    virtual bool setBounds(WindowRef Window, Rectangle Bounds) noexcept = 0;

    /// @brief 设置最小尺寸(逻辑点; 0 = 不限).
    virtual bool setMinimumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept = 0;

    /// @brief 设置最大尺寸(逻辑点; 0 = 不限).
    virtual bool setMaximumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept = 0;

    /// @brief 设置是否允许用户调整尺寸.
    virtual bool setResizable(WindowRef Window, bool Resizable) noexcept = 0;

    /// @brief 设置是否有最小化按钮; 行为策略立即生效(按钮视觉由后端尽力实现).
    virtual bool setMinimizable(WindowRef Window, bool Minimizable) noexcept = 0;

    /// @brief 设置是否有最大化按钮; 行为策略立即生效.
    virtual bool setMaximizable(WindowRef Window, bool Maximizable) noexcept = 0;

    /// @brief 设置是否可关闭; 关闭请求(系统按钮/requestClose)在 false 时被拒绝.
    virtual bool setClosable(WindowRef Window, bool Closable) noexcept = 0;

    /// @brief 设置是否带系统边框与标题栏.
    virtual bool setDecorated(WindowRef Window, bool Decorated) noexcept = 0;

    /// @brief 设置透明窗口(仅创建期可生效; 已创建窗口返回 false).
    virtual bool setTransparent(WindowRef Window, bool Transparent) noexcept = 0;

    /// @brief 设置是否可获得焦点.
    virtual bool setFocusable(WindowRef Window, bool Focusable) noexcept = 0;

    /// @brief 设置模态窗口(强制焦点并阻塞其他窗口; 层级升至 Modal).
    virtual bool setModal(WindowRef Window, bool Modal) noexcept = 0;

    /// @brief 设置是否允许交互式拖动(beginInteractiveMove 的开关).
    virtual bool setMoveable(WindowRef Window, bool Moveable) noexcept = 0;

    /// @brief 设置是否接受事件(false 时命中测试与输入路由跳过该窗口).
    virtual bool setActive(WindowRef Window, bool Active) noexcept = 0;

    /// @brief 设置是否置顶.
    virtual bool setAlwaysOnTop(WindowRef Window, bool AlwaysOnTop) noexcept = 0;

    /// @brief 切换全屏模式; 切换失败(如独占全屏不可用)返回 false 并保留原模式.
    virtual bool setFullscreen(WindowRef Window, EFullscreenMode Mode, MonitorRef Target) noexcept = 0;

    // ---- 数据型窗口属性 ----

    /// @brief 窗口不透明度(0..1).
    virtual bool setOpacity(WindowRef Window, float Opacity) noexcept = 0;

    /// @brief 宽高比约束(min/max; 0 = 不限).
    virtual bool setAspectRatio(WindowRef Window, float MinAspect, float MaxAspect) noexcept = 0;

    /// @brief 窗口图标(RGBA8 像素; 后端拷贝后可释放).
    virtual bool setWindowIcon(WindowRef Window, uint32_t Width, uint32_t Height,
                               std::span<uint8_t const> Rgba) noexcept = 0;

    /// @brief 不规则形状窗口(alpha 遮罩; 要求透明窗口).
    virtual bool setWindowShape(WindowRef Window, uint32_t Width, uint32_t Height,
                                std::span<uint8_t const> Alpha) noexcept = 0;

    /// @brief 任务栏进度(0..1; <0 清除; 平台尽力实现).
    virtual bool setTaskbarProgress(WindowRef Window, float Progress) noexcept = 0;

    // ---- 输入抓取/光标限制 ----

    /// @brief 鼠标钳制在窗口内.
    virtual bool setMouseGrab(WindowRef Window, bool MouseGrab) noexcept = 0;

    /// @brief 键盘独占.
    virtual bool setKeyboardGrab(WindowRef Window, bool KeyboardGrab) noexcept = 0;

    /// @brief 相对鼠标模式(隐藏光标 + 连续位移).
    virtual bool setRelativeMouseMode(WindowRef Window, bool Enabled) noexcept = 0;

    /// @brief 光标限制在窗口内某矩形(窗口本地坐标; W/H == 0 解除).
    virtual bool setMouseRect(WindowRef Window, int32_t X, int32_t Y,
                              uint32_t Width, uint32_t Height) noexcept = 0;

    // ---- 面板/穿透/外观 ----

    /// @brief 不激活面板: 接收输入但不激活(激活仲裁拒绝).
    virtual bool setNoActivate(WindowRef Window, bool NoActivate) noexcept = 0;

    /// @brief 点击穿透: 命中测试跳过本窗口.
    virtual bool setClickThrough(WindowRef Window, bool ClickThrough) noexcept = 0;

    /// @brief 深色标题栏(平台尽力实现).
    virtual bool setDarkTitlebar(WindowRef Window, bool DarkTitlebar) noexcept = 0;

    // ---- 命中测试区域 ----

    /// @brief 窗口整体是否可命中(命中测试过滤).
    virtual bool setHitTestable(WindowRef Window, bool HitTestable) noexcept = 0;

    /// @brief 命中测试区域(窗口本地坐标): 拖动区/resize 边框带.
    virtual bool setHitTestArea(WindowRef Window, WindowHitTestArea Area) noexcept = 0;

    /**
     * @brief 窗口内命中测试: 按窗口的 hit-test 区域判定.
     * @param Window 窗口句柄
     * @param X/Y 窗口本地坐标(逻辑点)
     * @return 区域类别; 窗口无效返回 Normal.
     */
    [[nodiscard]] virtual EWindowHitZone hitTestWindow(WindowRef Window,
                                                       int32_t X, int32_t Y) const noexcept = 0;

    // ---- 显示器 ----

    /// @brief 把窗口移动到指定显示器(保持尺寸; 定位到工作区左上角).
    virtual bool setMonitor(WindowRef Window, MonitorRef Monitor) noexcept = 0;

    // ---- 交互式拖动(moveable=true 的窗口; 坐标为虚拟桌面坐标) ----

    /// @brief 开始拖动(抓取点 = 按下时指针的桌面坐标).
    /// @return false: 窗口无效 / moveable=false / 已有拖动进行中.
    virtual bool beginInteractiveMove(WindowRef Window, int32_t GrabX, int32_t GrabY) noexcept = 0;

    /// @brief 拖动更新: 窗口按抓取点位移(指针桌面坐标).
    /// @return false: 无进行中的拖动.
    virtual bool updateInteractiveMove(int32_t X, int32_t Y) noexcept = 0;

    /// @brief 结束拖动(幂等).
    virtual void endInteractiveMove() noexcept = 0;

    /// @brief 正在被拖动的窗口; 无拖动返回 InvalidWindow.
    [[nodiscard]] virtual WindowRef interactiveMoveWindow() const noexcept = 0;

    // ---- 窗口状态命令 ----

    virtual bool showWindow(WindowRef Window) noexcept = 0;
    virtual bool hideWindow(WindowRef Window) noexcept = 0;
    virtual bool minimizeWindow(WindowRef Window) noexcept = 0;
    virtual bool maximizeWindow(WindowRef Window) noexcept = 0;
    virtual bool restoreWindow(WindowRef Window) noexcept = 0;

    /// @brief 提升窗口并请求输入焦点(桌面端).
    virtual bool raiseWindow(WindowRef Window) noexcept = 0;

    // ---- 查询 ----
    /**
     * @brief 获取窗口状态快照(O(1), 直接查询后端).
     * @param Window 窗口句柄
     * @return 状态快照; 句柄无效返回默认值并设置 getLastError.
     */
    [[nodiscard]] virtual WindowState getState(WindowRef Window) const noexcept = 0;

    /// @brief 窗口当前是否持有键盘焦点.
    [[nodiscard]] virtual bool isFocused(WindowRef Window) const noexcept = 0;

    /// @brief 当前持有键盘焦点的窗口; 无窗口持有焦点返回 InvalidWindow.
    [[nodiscard]] virtual WindowRef getFocusedWindow() const noexcept = 0;

    /// @brief 窗口安全区边距(移动端; 桌面端恒零).
    [[nodiscard]] virtual SafeAreaInsets getSafeArea(WindowRef Window) const noexcept = 0;

    /// @brief 软键盘遮挡区(移动端; 桌面端恒零).
    [[nodiscard]] virtual KeyboardInsets getKeyboardInsets(WindowRef Window) const noexcept = 0;

    /**
     * @brief 获取平台原生窗口句柄(供 RHI 创建 surface).
     * @param Window 窗口句柄
     * @return 带后端标签的原生句柄; 句柄无效返回 Null 标签并设置 getLastError.
     * @note 窗口生命周期内句柄保持有效; RHI 按 Backend 标签解释 Handle.
     */
    [[nodiscard]] virtual NativeWindowHandle getNativeHandle(WindowRef Window) const noexcept = 0;

    /// @brief 窗口对象(注册表持有; 句柄无效返回 nullptr).
    [[nodiscard]] virtual IGenericWindow* findWindow(WindowRef Window) noexcept = 0;

    /// @brief Z 序三元组排序视图(顶层 → 底层; 帧内有效).
    [[nodiscard]] virtual std::span<IGenericWindow* const> orderedWindows() const noexcept = 0;

    /// @brief 设置层级(Normal/Top/Modal/Overlay).
    virtual bool setLayer(WindowRef Window, EWindowLayer Layer) noexcept = 0;

    /// @brief 设置层内 Z 序(owned 窗口强制 = 宿主 + 1).
    virtual bool setZOrder(WindowRef Window, int32_t ZOrder) noexcept = 0;

    /// @brief 请求激活(按策略仲裁; 帧末生效).
    virtual bool requestActivation(WindowRef Window, bool UserGesture) noexcept = 0;

    /// @brief 虚拟桌面坐标 → 顶层命中窗口(模态层截断 + HitTestable 过滤).
    [[nodiscard]] virtual WindowRef windowFromPoint(int32_t X, int32_t Y) const noexcept = 0;

    /// @brief 帧首执行跨线程命令队列(postCommand 投递; 主线程).
    virtual void executeCommands() noexcept = 0;

    /// @brief 帧末结算窗口运动状态: 对本帧无后续移动/缩放事件的窗口派发
    ///        MoveEnd/ResizeEnd 窗口级事件(合成交互式移动/缩放结束边界).
    virtual void finalizeWindowMotion() noexcept = 0;

    /// @brief 帧末统一析构延迟销毁窗口(事件回调栈内不析构).
    virtual void flushDestroyedWindows() noexcept = 0;

    /// @brief 注册窗口 key(WindowCommand::Send 的定向投递目标; 自由字符串).
    virtual void setWindowKey(WindowRef Window, std::string_view Key) noexcept = 0;

    // ---- 错误 ----

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& getLastError() const noexcept = 0;
};

} // namespace infra
