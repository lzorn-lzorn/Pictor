#pragma once

#include <infra/math/Geometry.hpp>
#include <infra/platform/IEventSource.hpp>
#include <infra/platform/IMonitorManager.hpp>
#include <infra/platform/IServices.hpp>
#include <infra/platform/IWindowManager.hpp>
#include <infra/platform/font/FontTypes.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra {

// ============================ 回调上下文 ===================================

/**
 * @brief 事件投递口: 后端把翻译好的 PlatformEvent 交给前端队列.
 * @note 任意线程可调用(前端队列线程安全); Stamp/Seq 由前端填充.
 */
class EventPoster {
public:
    virtual ~EventPoster() = default;

    /**
     * @brief 投递一个平台事件.
     * @param Event 翻译好的事件
     * @return 入队成功返回 true; 队列满丢弃返回 false.
     */
    [[nodiscard]] virtual bool post(PlatformEvent Event) noexcept = 0;
};

/**
 * @brief 窗口 token 解析器: 后端把自持的窗口 token 解析为前端 WindowRef.
 * @note 仅在事件翻译时使用(主线程); 未知 token 返回 InvalidWindow.
 */
class WindowResolver {
public:
    virtual ~WindowResolver() = default;

    /**
     * @brief 解析窗口 token 为前端句柄.
     * @param Token 后端窗口 token(createNativeWindow 时由前端分配并传入)
     * @return 对应 WindowRef; token 未知/窗口已销毁返回 InvalidWindow.
     */
    [[nodiscard]] virtual WindowRef resolveWindowToken(uint64_t Token) const noexcept = 0;
};

/**
 * @brief 后端初始化上下文: 前端提供给后端的回调服务.
 */
struct BackendContext {
    EventPoster    *Poster{nullptr};         ///< 事件投递(任意线程)
    WindowResolver *WindowResolver{nullptr}; ///< 窗口 token 解析(主线程)
};

// ============================ 后端接口 =====================================

/**
 * @brief 平台后端原语接口: 每份平台实现(SDL3 / Win32 / Cocoa / Android ...)
 *        只实现本接口, 与前端解耦.
 * @note 线程契约: 除 pumpNativeEvents 的"翻译并投递"环节(可发生在任意线程)
 *       与标注外, 全部调用须在主线程; 失败以 bool + getBackendError() 表达.
 *
 * token 约定: 窗口/显示器均使用 uint64_t token 标识原生对象 ——
 *   窗口 token 由前端分配并在 createNativeWindow 时传入, 后端自建
 *   token→原生对象映射; 显示器 token 由后端定义(如 SDL_DisplayID / HMONITOR),
 *   在显示器生命周期内保持稳定, 前端据此对账热插拔.
 */
class IApplicationBackend {
public:
    virtual ~IApplicationBackend() = default;

    /// @brief 后端名(小写 ASCII, 如 "sdl3" / "null" / "mock"), 日志与诊断用.
    [[nodiscard]] virtual char const* getName() const noexcept = 0;

    /**
     * @brief 初始化后端(原生子系统初始化 + 能力上报).
     * @param Ctx 前端回调上下文(保存供事件翻译使用)
     * @return 成功返回 true; 失败返回 false 并设置 getBackendError.
     */
    [[nodiscard]] virtual bool init(BackendContext const& Ctx) = 0;

    /// @brief 关闭后端(幂等); 所有窗口/资源必须先于本调用释放.
    virtual void shutdown() noexcept = 0;

    /// @brief 后端能力(initialize 后可用).
    [[nodiscard]] virtual AppCapabilities const& getCapabilities() const noexcept = 0;

    /// @brief 最近一次后端错误的可读文本(UTF-8).
    [[nodiscard]] virtual char const* getBackendError() const noexcept = 0;

    /**
     * @brief 驱动原生消息泵并把事件翻译投递到 Poster.
     * @param Policy 阻塞策略(与 EPumpPolicy 对应)
     * @param TimeoutMicroseconds WaitTimeout 策略的超时(微秒)
     * @note 移动端无泵: 事件由系统回调直接投递, 本函数为空操作.
     */
    virtual void pumpNativeEvents(EPumpPolicy Policy, uint64_t TimeoutMicroseconds) noexcept = 0;

    // ============================ 窗口原语 =================================

    /// @brief 创建原生窗口并绑定到 Token.
    [[nodiscard]] virtual bool createNativeWindow(uint64_t Token, WindowDescriptor const& Desc) = 0;

    /// @brief 销毁原生窗口(幂等).
    virtual void destroyNativeWindow(uint64_t Token) noexcept = 0;

    [[nodiscard]] virtual bool setNativeWindowTitle(uint64_t Token, std::string_view Title) = 0;
    [[nodiscard]] virtual bool setNativeWindowBounds(uint64_t Token, Rectangle Bounds) = 0;
    [[nodiscard]] virtual bool setNativeWindowMinimumSize(uint64_t Token, uint32_t Width, uint32_t Height) = 0;
    [[nodiscard]] virtual bool setNativeWindowMaximumSize(uint64_t Token, uint32_t Width, uint32_t Height) = 0;
    [[nodiscard]] virtual bool setNativeWindowResizable(uint64_t Token, bool Resizable) = 0;
    /// @brief 最小化按钮开关(视觉); 无该能力的平台返回 false(前端策略仍生效).
    [[nodiscard]] virtual bool setNativeWindowMinimizable(uint64_t Token, bool Minimizable) = 0;
    /// @brief 最大化按钮开关(视觉); 无该能力的平台返回 false(前端策略仍生效).
    [[nodiscard]] virtual bool setNativeWindowMaximizable(uint64_t Token, bool Maximizable) = 0;
    /// @brief 关闭按钮/菜单项开关(视觉); 无该能力的平台返回 false(前端策略仍生效).
    [[nodiscard]] virtual bool setNativeWindowClosable(uint64_t Token, bool Closable) = 0;
    /// @brief 系统边框开关(运行时可切换).
    [[nodiscard]] virtual bool setNativeWindowDecorated(uint64_t Token, bool Decorated) = 0;
    /// @brief 透明窗口开关(多数平台仅创建期可设; 已创建窗口返回 false).
    [[nodiscard]] virtual bool setNativeWindowTransparent(uint64_t Token, bool Transparent) = 0;
    /// @brief 是否可获得焦点.
    [[nodiscard]] virtual bool setNativeWindowFocusable(uint64_t Token, bool Focusable) = 0;
    /// @brief 原生模态开关(阻塞其他窗口输入).
    [[nodiscard]] virtual bool setNativeWindowModal(uint64_t Token, bool Modal) = 0;
    [[nodiscard]] virtual bool setNativeWindowAlwaysOnTop(uint64_t Token, bool AlwaysOnTop) = 0;

    // ---- 数据型窗口属性 ----

    /// @brief 窗口不透明度(0..1).
    [[nodiscard]] virtual bool setNativeWindowOpacity(uint64_t Token, float Opacity) = 0;
    /// @brief 宽高比约束(min/max; 0 = 不限).
    [[nodiscard]] virtual bool setNativeWindowAspectRatio(uint64_t Token, float MinAspect,
                                                          float MaxAspect) = 0;
    /// @brief 窗口图标(RGBA8 像素; 后端拷贝后调用方可释放).
    [[nodiscard]] virtual bool setNativeWindowIcon(uint64_t Token, uint32_t Width, uint32_t Height,
                                                   std::span<uint8_t const> Rgba) = 0;
    /// @brief 不规则形状窗口(alpha 遮罩; 要求透明窗口).
    [[nodiscard]] virtual bool setNativeWindowShape(uint64_t Token, uint32_t Width, uint32_t Height,
                                                    std::span<uint8_t const> Alpha) = 0;
    /// @brief 任务栏进度(0..1; <0 清除); 无能力平台返回 false.
    [[nodiscard]] virtual bool setNativeWindowTaskbarProgress(uint64_t Token, float Progress) = 0;

    // ---- 输入抓取/光标限制 ----

    [[nodiscard]] virtual bool setNativeWindowMouseGrab(uint64_t Token, bool MouseGrab) = 0;
    [[nodiscard]] virtual bool setNativeWindowKeyboardGrab(uint64_t Token, bool KeyboardGrab) = 0;
    [[nodiscard]] virtual bool setNativeWindowRelativeMouseMode(uint64_t Token, bool Enabled) = 0;
    /// @brief 光标限制矩形(窗口本地坐标); W/H == 0 解除.
    [[nodiscard]] virtual bool setNativeWindowMouseRect(uint64_t Token, Rectangle Rect) = 0;

    // ---- 外观/命中测试 ----

    /// @brief 深色标题栏; 无能力平台返回 false(前端属性仍生效).
    [[nodiscard]] virtual bool setNativeWindowDarkTitlebar(uint64_t Token, bool DarkTitlebar) = 0;
    /// @brief 命中测试区域(drag/resize 边框带; 空区域 = 整个窗口 Normal).
    [[nodiscard]] virtual bool setNativeWindowHitTest(uint64_t Token,
                                                      WindowHitTestArea const& Area) = 0;
    [[nodiscard]] virtual bool setNativeWindowFullscreen(uint64_t Token, EFullscreenMode Mode, uint64_t MonitorToken) = 0;
    [[nodiscard]] virtual bool showNativeWindow(uint64_t Token) = 0;
    [[nodiscard]] virtual bool hideNativeWindow(uint64_t Token) = 0;
    [[nodiscard]] virtual bool minimizeNativeWindow(uint64_t Token) = 0;
    [[nodiscard]] virtual bool maximizeNativeWindow(uint64_t Token) = 0;
    [[nodiscard]] virtual bool restoreNativeWindow(uint64_t Token) = 0;
    [[nodiscard]] virtual bool raiseNativeWindow(uint64_t Token) = 0;

    /// @brief 查询窗口状态快照(窗口不存在返回默认值).
    [[nodiscard]] virtual WindowState queryNativeWindowState(uint64_t Token) const = 0;

    /// @brief 查询窗口安全区(桌面后端恒零).
    [[nodiscard]] virtual SafeAreaInsets queryNativeSafeArea(uint64_t Token) const = 0;

    /// @brief 查询软键盘遮挡区(桌面后端恒零).
    [[nodiscard]] virtual KeyboardInsets queryNativeKeyboardInsets(uint64_t Token) const = 0;

    /// @brief 查询原生窗口句柄(供 RHI 创建 surface).
    [[nodiscard]] virtual NativeWindowHandle queryNativeWindowHandle(uint64_t Token) const = 0;

    // ============================ 显示器原语 ===============================

    /// @brief 当前显示器 token 列表(稳定标识, 前端据此对账热插拔).
    [[nodiscard]] virtual std::vector<uint64_t> getNativeMonitorTokens() const = 0;

    /// @brief 主显示器 token; 无显示器返回 0.
    [[nodiscard]] virtual uint64_t getNativePrimaryMonitor() const = 0;

    /**
     * @brief 显示器拓扑版本号: 显示器增删/模式变化时递增, 前端据此触发对账.
     */
    [[nodiscard]] virtual uint64_t getNativeMonitorRevision() const noexcept = 0;

    /// @brief 窗口当前所在显示器 token; 未知返回 0.
    [[nodiscard]] virtual uint64_t getNativeMonitorOfWindow(uint64_t WindowToken) const = 0;

    /// @brief 查询显示器属性(未知 token 返回默认值).
    [[nodiscard]] virtual MonitorProperties queryNativeMonitorProperties(uint64_t MonitorToken) const = 0;

    /// @brief 查询显示器支持的显示模式(未知 token 返回空).
    [[nodiscard]] virtual std::vector<DisplayMode> queryNativeDisplayModes(uint64_t MonitorToken) const = 0;

    /// @brief 设置显示模式(通常需独占全屏窗口).
    [[nodiscard]] virtual bool setNativeDisplayMode(uint64_t MonitorToken, DisplayMode const& Mode) = 0;

    // ============================ 服务原语 =================================

    [[nodiscard]] virtual bool setNativeClipboardText(std::string_view Text) = 0;
    [[nodiscard]] virtual std::string getNativeClipboardText() = 0;
    [[nodiscard]] virtual bool hasNativeClipboardText() = 0;

    [[nodiscard]] virtual bool startNativeTextInput(uint64_t WindowToken, Rectangle CaretRect) = 0;
    [[nodiscard]] virtual bool stopNativeTextInput(uint64_t WindowToken) = 0;
    [[nodiscard]] virtual bool isNativeTextInputActive(uint64_t WindowToken) const = 0;
    [[nodiscard]] virtual bool setNativeCaretRect(uint64_t WindowToken, Rectangle CaretRect) = 0;

    [[nodiscard]] virtual bool showNativeCursor(bool Show) = 0;
    [[nodiscard]] virtual bool isNativeCursorVisible() = 0;
    [[nodiscard]] virtual bool setNativeCursorShape(ECursorShape Shape) = 0;
    [[nodiscard]] virtual bool warpNativePointer(uint64_t WindowToken, int32_t X, int32_t Y) = 0;

    // ============================ 字体原语 =================================
    // 字体发现与窗口后端解耦: 无字体能力的后端返回空结果 + 能力标志 false
    // (见 AppCapabilities), 引擎据此降级为"仅随包字体".

    /// @brief 枚举系统字体(含样式条目); 无能力返回空.
    [[nodiscard]] virtual std::vector<FontDescriptor> enumerateNativeFonts() = 0;

    /// @brief 匹配系统字体(精确失败走系统回退); 无能力返回空结果.
    [[nodiscard]] virtual FontMatchResult matchNativeFont(FontMatchRequest const& Request) = 0;

    /// @brief 指定语言的系统回退链; 无能力返回空.
    [[nodiscard]] virtual std::vector<FontMatchResult> getNativeFontFallbackChain(std::string_view Language) = 0;

    /**
     * @brief 字体库版本号: 字体安装/卸载/变更时递增, 前端 pump 期间对账后
     *        发出 FontDatabaseChanged 事件(与显示器拓扑同一模式).
     */
    [[nodiscard]] virtual uint64_t getNativeFontRevision() const noexcept = 0;
};

} // namespace infra
