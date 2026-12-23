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
 */
struct WindowDescriptor {
    std::string Title{"Pictor"};
    Rectangle   Bounds{0, 0, 1280, 720};   ///< 初始位置与逻辑尺寸
    MonitorRef  Monitor{InvalidMonitor};   ///< 目标显示器; InvalidMonitor = 主显示器
    uint32_t    MinWidth{0};               ///< 0 = 不限
    uint32_t    MinHeight{0};              ///< 0 = 不限
    uint32_t    MaxWidth{0};               ///< 0 = 不限
    uint32_t    MaxHeight{0};              ///< 0 = 不限
    bool        Resizable{true};
    bool        Borderless{false};
    bool        AlwaysOnTop{false};
    bool        InitiallyHidden{false};
    bool        HighDpi{true};
    bool        UseDefaultPosition{true};  ///< true=由系统决定位置, 忽略 Bounds.X/Y
    // ---- 多窗口关系与层级(A 方案 §4) ----
    WindowRef   Parent{InvalidWindow};     ///< Child/Owned 的宿主
    EWindowRelationship Relationship{EWindowRelationship::Top};
    EWindowLayer Layer{EWindowLayer::Normal};
    int32_t      ZOrder{0};
    EActivationPolicy ActivationPolicy{EActivationPolicy::Auto};
    bool         HitTestable{true};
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
 * @note 线程契约: 全部调用(除标注外)须在主线程; 失败以 EStatus + lastError() 表达.
 */
class IWindowManager {
public:
    virtual ~IWindowManager() = default;

    // ---- 生命周期 ----

    /**
     * @brief 创建窗口.
     * @param Desc 创建参数(Min/Max 同非零时须 Min <= Max, 尺寸须为正).
     * @return 新窗口句柄; 失败返回 InvalidWindow 并设置 lastError.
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

    /// @brief 设置是否置顶.
    virtual bool setAlwaysOnTop(WindowRef Window, bool AlwaysOnTop) noexcept = 0;

    /// @brief 切换全屏模式; 切换失败(如独占全屏不可用)返回 false 并保留原模式.
    virtual bool setFullscreen(WindowRef Window, EFullscreenMode Mode, MonitorRef Target) noexcept = 0;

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
     * @return 状态快照; 句柄无效返回默认值并设置 lastError.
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
     * @return 带后端标签的原生句柄; 句柄无效返回 Null 标签并设置 lastError.
     * @note 窗口生命周期内句柄保持有效; RHI 按 Backend 标签解释 Handle.
     */
    [[nodiscard]] virtual NativeWindowHandle getNativeHandle(WindowRef Window) const noexcept = 0;

    // ---- 窗口对象与多窗口机制(A 方案 §4) ----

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

    /// @brief 帧末统一析构延迟销毁窗口(事件回调栈内不析构).
    virtual void flushDestroyedWindows() noexcept = 0;

    /// @brief 注册窗口 key(WindowCommand::Send 的定向投递目标; 自由字符串).
    virtual void setWindowKey(WindowRef Window, std::string_view Key) noexcept = 0;

    // ---- 错误 ----

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& lastError() const noexcept = 0;
};

} // namespace infra
