// ApplicationImpl.hpp — GenericApplication 前端实现(内部): 后端持有 + 事件
// 队列 + 五子模块管理器.
//
// 前端职责(平台无关, 唯一一份):
//   * 后端实例生命周期(initialize/shutdown 逆序);
//   * EventPoster / WindowResolver 两个回调口的实现(交给后端翻译用);
//   * 生命周期状态(由后端事件驱动, 原子);
//   * 显示器对账(reconcile): 后端只上报"拓扑版本号", 前端比对 token 集合
//     与属性快照, 自行发出 MonitorConnected / MonitorDisconnected /
//     MonitorPropertiesChanged —— 对账逻辑平台无关, 因此可被 Mock 后端测试;
//   * 各子模块管理器的句柄表与错误槽.
//
// 本目录(impl/)之外的唯一公开头为 GenericApplication.hpp 与各接口头.

#pragma once

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/font/IFontManager.hpp>
#include <infra/platform/impl/EventQueue.hpp>
#include <infra/platform/impl/HandleTable.hpp>

#include <atomic>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace infra::platform {

/**
 * @brief 窗口管理器实现(前端): 句柄表 + 后端转发 + 生命周期事件.
 */
class WindowManagerImpl final : public IWindowManager {
public:
    explicit WindowManagerImpl(ApplicationImpl &Owner) noexcept;

    [[nodiscard]] WindowRef createWindow(WindowDescriptor const& Desc) noexcept override;
    bool destroyWindow(WindowRef Window) noexcept override;
    [[nodiscard]] bool isWindowValid(WindowRef Window) const noexcept override;

    bool setTitle(WindowRef Window, std::string_view Title) noexcept override;
    bool setBounds(WindowRef Window, Rectangle Bounds) noexcept override;
    bool setMinimumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept override;
    bool setMaximumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept override;
    bool setResizable(WindowRef Window, bool Resizable) noexcept override;
    bool setAlwaysOnTop(WindowRef Window, bool AlwaysOnTop) noexcept override;
    bool setFullscreen(WindowRef Window, EFullscreenMode Mode, MonitorRef Target) noexcept override;

    bool showWindow(WindowRef Window) noexcept override;
    bool hideWindow(WindowRef Window) noexcept override;
    bool minimizeWindow(WindowRef Window) noexcept override;
    bool maximizeWindow(WindowRef Window) noexcept override;
    bool restoreWindow(WindowRef Window) noexcept override;
    bool raiseWindow(WindowRef Window) noexcept override;

    [[nodiscard]] WindowState getState(WindowRef Window) const noexcept override;
    [[nodiscard]] bool isFocused(WindowRef Window) const noexcept override;
    [[nodiscard]] WindowRef getFocusedWindow() const noexcept override;
    [[nodiscard]] SafeAreaInsets getSafeArea(WindowRef Window) const noexcept override;
    [[nodiscard]] KeyboardInsets getKeyboardInsets(WindowRef Window) const noexcept override;
    [[nodiscard]] NativeWindowHandle getNativeHandle(WindowRef Window) const noexcept override;

    [[nodiscard]] PlatformError const& lastError() const noexcept override;

    // ---- 前端内部接口 ----

    /// @brief 由 token 反查窗口句柄(WindowResolver 用).
    [[nodiscard]] WindowRef findRefByToken(uint64_t Token) const noexcept;

    /// @brief 由句柄反查后端 token(供兄弟管理器使用); 无效返回 0.
    [[nodiscard]] uint64_t findTokenByRef(WindowRef Window) const noexcept;

    /// @brief 关闭阶段销毁全部窗口(不发出事件).
    void destroyAllForShutdown() noexcept;

private:
    /// @brief 解析句柄为后端 token; 失败设置错误并返回 0.
    [[nodiscard]] uint64_t resolveToken(WindowRef Window) const noexcept;
    void                   setError(EStatus Code, std::string Message) const noexcept;

    ApplicationImpl                 &Owner;
    HandleTable<uint64_t>            Windows;       // WindowRef → 后端 token
    std::unordered_map<uint64_t, WindowRef> TokenToRef;  // 后端 token → WindowRef
    mutable PlatformError            LastError;
};

/**
 * @brief 显示器管理器实现(前端): 句柄表 + 热插拔对账.
 */
class MonitorManagerImpl final : public IMonitorManager {
public:
    explicit MonitorManagerImpl(ApplicationImpl &Owner) noexcept;

    [[nodiscard]] uint32_t getCount() const noexcept override;
    [[nodiscard]] MonitorRef getPrimaryMonitor() const noexcept override;
    [[nodiscard]] MonitorRef getMonitorOfWindow(WindowRef Window) const noexcept override;
    [[nodiscard]] bool isMonitorValid(MonitorRef Monitor) const noexcept override;
    [[nodiscard]] MonitorProperties getProperties(MonitorRef Monitor) const noexcept override;
    [[nodiscard]] std::vector<DisplayMode> getDisplayModes(MonitorRef Monitor) const noexcept override;
    bool setDisplayMode(MonitorRef Monitor, DisplayMode const& Mode) noexcept override;

    [[nodiscard]] PlatformError const& lastError() const noexcept override;

    /**
     * @brief 显示器对账: 比对后端拓扑版本号, 处理增删改并发出事件.
     * @param Force 强制全量对账(初始化时 true, 使已有显示器发出 Connected)
     * @note 主线程调用; 平台无关逻辑, Mock 后端可完整测试.
     */
    void reconcile(bool Force) noexcept;

    /// @brief 由句柄反查后端 token(供兄弟管理器使用); 无效返回 0.
    [[nodiscard]] uint64_t resolveToken(MonitorRef Monitor) const noexcept;

private:
    void setError(EStatus Code, std::string Message) const noexcept;

    ApplicationImpl &Owner;
    HandleTable<uint64_t>                       Monitors;       // MonitorRef → 后端 token
    std::unordered_map<uint64_t, MonitorRef>    TokenToRef;     // 后端 token → MonitorRef
    std::unordered_map<uint64_t, MonitorProperties> LastProperties;  // 属性快照(差异检测)
    uint64_t                                    LastRevision{UINT64_MAX};
    mutable PlatformError                       LastError;
};

/**
 * @brief 事件源实现(前端): 泵驱动 + 队列输出 + 过滤掩码.
 */
class EventSourceImpl final : public IEventSource {
public:
    explicit EventSourceImpl(ApplicationImpl &Owner) noexcept;

    void pump(EPumpPolicy Policy) noexcept override;
    void setWaitTimeout(uint64_t Microseconds) noexcept override;
    [[nodiscard]] std::span<PlatformEvent const> drain() noexcept override;
    [[nodiscard]] bool post(PlatformEvent Event) noexcept override;
    void setEventFilter(uint64_t Mask) noexcept override;
    [[nodiscard]] uint64_t getEventFilter() const noexcept override;
    [[nodiscard]] EventSourceStats getStats() const noexcept override;

    [[nodiscard]] PlatformError const& lastError() const noexcept override;

private:
    void setError(EStatus Code, std::string Message) const noexcept;

    ApplicationImpl &Owner;
    uint64_t         WaitTimeoutMicroseconds{0};
    uint64_t         FilterMask{EventFilterAll};
    mutable PlatformError LastError;
};

/**
 * @brief 呈现面管理器实现(前端): 交换链生命周期登记 + RHI 提供者转发.
 */
class SurfaceManagerImpl final : public ISurfaceManager {
public:
    explicit SurfaceManagerImpl(ApplicationImpl &Owner) noexcept;

    void setSurfaceProvider(ISurfaceProvider *Provider) noexcept override;
    [[nodiscard]] SurfaceRef createSurface(SurfaceDescriptor const& Desc) noexcept override;
    bool destroySurface(SurfaceRef Surface) noexcept override;
    bool resizeSurface(SurfaceRef Surface, uint32_t Width, uint32_t Height) noexcept override;
    bool presentSurface(SurfaceRef Surface) noexcept override;
    bool setPresentMode(SurfaceRef Surface, EPresentMode Present) noexcept override;
    [[nodiscard]] SurfaceInfo getSurfaceInfo(SurfaceRef Surface) const noexcept override;

    [[nodiscard]] PlatformError const& lastError() const noexcept override;

    /// @brief 关闭阶段销毁全部呈现面.
    void destroyAllForShutdown() noexcept;

private:
    struct SurfaceSlot {
        void       *Swapchain{nullptr};
        SurfaceInfo Info;
    };

    void setError(EStatus Code, std::string Message) const noexcept;

    ApplicationImpl       &Owner;
    ISurfaceProvider      *Provider{nullptr};
    HandleTable<SurfaceSlot> Surfaces;
    mutable PlatformError LastError;
};

/**
 * @brief 窗口系统服务实现(前端): 后端薄转发 + 错误映射.
 */
class ServicesImpl final : public IServices {
public:
    explicit ServicesImpl(ApplicationImpl &Owner) noexcept;

    bool setClipboardText(std::string_view Text) noexcept override;
    [[nodiscard]] std::string getClipboardText() noexcept override;
    [[nodiscard]] bool hasClipboardText() noexcept override;
    bool startTextInput(WindowRef Window, Rectangle CaretRect) noexcept override;
    bool stopTextInput(WindowRef Window) noexcept override;
    [[nodiscard]] bool isTextInputActive(WindowRef Window) const noexcept override;
    bool setCaretRect(WindowRef Window, Rectangle CaretRect) noexcept override;
    bool showCursor(bool Show) noexcept override;
    [[nodiscard]] bool isCursorVisible() noexcept override;
    bool setCursorShape(ECursorShape Shape) noexcept override;
    bool warpPointer(WindowRef Window, int32_t X, int32_t Y) noexcept override;

    [[nodiscard]] PlatformError const& lastError() const noexcept override;

private:
    /// @brief 校验窗口句柄并解析为后端 token; 失败设置错误并返回 0.
    [[nodiscard]] uint64_t resolveWindow(WindowRef Window) const noexcept;
    void                   setError(EStatus Code, std::string Message) const noexcept;

    ApplicationImpl    &Owner;
    mutable PlatformError LastError;
};

/**
 * @brief 系统字体管理器实现(前端): 后端转发 + 字体库变更对账.
 *
 * 对账模型(与显示器热插拔同构): 后端维护字体库版本号, 本实现在 pump 期间
 * 比对版本, 变化时发出 FontDatabaseChanged 事件 —— 引擎侧收到事件后自行
 * 重新枚举/重匹配(字体集合冷路径, 前端不做全量缓存).
 */
class FontManagerImpl final : public IFontManager {
public:
    explicit FontManagerImpl(ApplicationImpl &Owner) noexcept;

    [[nodiscard]] std::vector<FontDescriptor> enumerateSystemFonts() noexcept override;
    [[nodiscard]] FontMatchResult matchFont(FontMatchRequest const& Request) noexcept override;
    [[nodiscard]] std::vector<FontMatchResult> fallbackChain(std::string_view Language) noexcept override;

    [[nodiscard]] PlatformError const& lastError() const noexcept override;

    /**
     * @brief 字体库对账: 首次调用仅记录基线; 之后版本号变化时发出
     *        FontDatabaseChanged 事件.
     * @note 主线程调用; 平台无关逻辑, Mock 后端可完整测试.
     */
    void reconcile() noexcept;

private:
    void setError(EStatus Code, std::string Message) const noexcept;

    ApplicationImpl &Owner;
    uint64_t         LastRevision{UINT64_MAX};
    mutable PlatformError LastError;
};

/**
 * @brief 平台前端核心: 持有后端与全部子模块, 实现 EventPoster / WindowResolver.
 */
class ApplicationImpl final : public EventPoster, public WindowResolver {
public:
    explicit ApplicationImpl(AppInitDescriptor Desc) noexcept;
    ~ApplicationImpl() override;

    ApplicationImpl(ApplicationImpl const&) = delete;
    ApplicationImpl& operator=(ApplicationImpl const&) = delete;

    /**
     * @brief 初始化: 后端 init → 能力上报 → 显示器全量对账.
     * @return 成功返回 true; 失败设置 lastError.
     */
    [[nodiscard]] bool init();

    /// @brief 关闭(幂等): 逆序 surface → 窗口 → 后端.
    void shutdown() noexcept;

    [[nodiscard]] bool isInitialized() const noexcept { return BackendActive; }
    [[nodiscard]] bool isBackendActive() const noexcept { return BackendActive; }

    [[nodiscard]] EAppLifecycle getLifecycle() const noexcept;
    [[nodiscard]] AppCapabilities const& getCapabilities() const noexcept;

    [[nodiscard]] IApplicationBackend *backend() noexcept { return Desc.Backend.get(); }

    [[nodiscard]] WindowManagerImpl &windowManager() noexcept { return *WindowManager; }
    [[nodiscard]] MonitorManagerImpl &monitorManager() noexcept { return *MonitorManager; }
    [[nodiscard]] EventSourceImpl &eventSource() noexcept { return *EventSource; }
    [[nodiscard]] SurfaceManagerImpl &surfaceManager() noexcept { return *SurfaceManager; }
    [[nodiscard]] ServicesImpl &services() noexcept { return *Services; }
    [[nodiscard]] FontManagerImpl &fontManager() noexcept { return *FontManager; }
    [[nodiscard]] EventQueue &queue() noexcept { return Queue; }

    /// @brief 分配新窗口 token(从 1 起, 0 保留为无效).
    [[nodiscard]] uint64_t allocateWindowToken() noexcept { return NextWindowToken++; }

    void        setError(EStatus Code, std::string Message) noexcept;
    [[nodiscard]] PlatformError const& lastError() const noexcept { return LastError; }

    // ---- EventPoster(任意线程) ----
    [[nodiscard]] bool post(PlatformEvent Event) noexcept override;

    // ---- WindowResolver(主线程) ----
    [[nodiscard]] WindowRef resolveWindowToken(uint64_t Token) const noexcept override;

private:
    AppInitDescriptor Desc;
    AppCapabilities   Capabilities;
    bool              BackendActive{false};
    std::atomic<EAppLifecycle> Lifecycle{EAppLifecycle::Inactive};
    EventQueue        Queue;
    uint64_t          NextWindowToken{1};

    std::unique_ptr<WindowManagerImpl>  WindowManager;
    std::unique_ptr<MonitorManagerImpl> MonitorManager;
    std::unique_ptr<EventSourceImpl>    EventSource;
    std::unique_ptr<SurfaceManagerImpl> SurfaceManager;
    std::unique_ptr<ServicesImpl>       Services;
    std::unique_ptr<FontManagerImpl>    FontManager;

    mutable PlatformError LastError;
};

} // namespace infra::platform
