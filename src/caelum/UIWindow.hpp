// UIWindow.hpp — 窗口描述与运行时窗口对象(补充方案 §1/§2/§3).
//
// 一个 json 窗口文件 = { version, schema, root }: schema 是窗口元数据
// (UIWindowSchema), root 是控件树(经 UILoader 建树)。运行时对象 UIWindow
// 由 UIWindowManager 注册表持有, 携带生命周期状态机、Z 序三元组
// (Layer, ZOrder, CreateSeq)、父子/持有关系与路由上下文。
//
// 反射约定: schema 字段名/枚举名/事件名与 UIWindowLoader 内的名称表完全
// 一致(按名字串查找, 运行时创建对象与调用处理器); 枚举值用 PascalCase,
// 事件名用 snake_case(on_*)。

#pragma once
#include <infra/common/Export.hpp>

#include <infra/platform/PlatformTypes.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/StringId.hpp>
#include <caelum/UIBusMessage.hpp>
#include <caelum/UITypes.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

class UIRoot;
class Widget;
class UIWindowManager;
class UIApplication;
class UIMediaRouter;

// ---- 窗口类型(WindowType): 缺省行为见补充方案 §1.6 ----
// 通用窗口机制的枚举唯一事实在 infra(infra::EWindowType); caelum 以别名
// 复用 —— Popup/Tooltip 的原生弹层语义由底层后端实现.
using EWindowType = infra::EWindowType;

// ---- 生命周期(Lifetime) ----
enum class EWindowLifetime : uint8_t
{
    Persistent,  // "Persistent": 手动关闭
    Transient,   // "Transient": 失焦自动关闭(弹层)
};

// ---- 打开模式(OpenMode) ----
enum class EOpenMode : uint8_t
{
    New,        // "New": 总是新建实例
    Singleton,  // "Singleton": 同 key 聚焦已有实例
    Reuse,      // "Reuse": 复用隐藏实例
};

// ---- 窗口动画 ----
enum class EWindowAnimation : uint8_t
{
    None,    // "None"
    Fade,    // "Fade"
    Slide,   // "Slide"
    Scale,   // "Scale"
};

// ---- 焦点获取策略 / 激活策略 / Z 序层级 / 窗口关系(A 方案 §5 拆分) ----
// 通用窗口机制的唯一事实在 infra(infra::EWindowLayer 等); caelum 以别名
// 复用 —— schema 语义(EWindowType/生命周期/打开模式等)留在 UI 层.
using EFocusPolicy        = infra::EFocusPolicy;
using EActivationPolicy   = infra::EActivationPolicy;
using EWindowLayer        = infra::EWindowLayer;
using EWindowRelationship = infra::EWindowRelationship;

// ---- 子窗口默认布局(ChildrenLayout) ----
// 通用窗口机制的枚举唯一事实在 infra(infra::EChildrenLayout); caelum 以别名
// 复用 —— 布局算法由底层窗口管理器实现, UI 层只透传 schema 语义.
using EChildrenLayout = infra::EChildrenLayout;

// ---- 音频仲裁策略(AudioPolicy; 仲裁域 = 音频总线) ----
enum class EAudioPolicy : uint8_t
{
    Concurrent,   // "Concurrent": 不参与仲裁也不受压
    Auto,         // "Auto": 有 DuckOthers/Exclusive 活跃源时被 duck
    DuckOthers,   // "DuckOthers": 压制本总线其他非 Concurrent 源
    Exclusive,    // "Exclusive": 本总线同时至多一个, 按 priority 仲裁
};

// ---- 媒体键响应范围 ----
enum class EMediaKeysScope : uint8_t
{
    Global,   // "Global": 允许兜底到最近媒体窗口
    Focused,  // "Focused": 仅活跃窗口
    None,     // "None": 不响应媒体键
};

// ---- 窗口生命周期状态 ----
enum class EWindowState : uint8_t
{
    Created,     // 已加载未显示
    Shown,       // 显示中
    Hidden,      // 显式隐藏
    Minimized,   // 最小化
    Maximized,   // 最大化
    Closing,     // 关闭请求中(on_close 未决)
    Closed,      // 已关闭, 等待销毁
    Destroyed,   // 已销毁(仅调试可见)
};

// ---- 窗口级事件(JSON "events" 键; 处理器 id 经 UIHandlerRegistry) ----
enum class EWindowEvent : uint8_t
{
    Open,             // "on_open"
    Close,            // "on_close"   返回 false 阻止关闭
    Show,             // "on_show"
    Hide,             // "on_hide"
    Minimize,         // "on_minimize"
    Maximize,         // "on_maximize"
    Restore,          // "on_restore"
    Focus,            // "on_focus"
    Blur,             // "on_blur"
    Resize,           // "on_resize"
    Move,             // "on_move"
    DropFile,         // "on_drop_file"
    FullscreenChange, // "on_fullscreen_change"
    AudioFocusGain,   // "on_audio_focus_gain"
    AudioFocusLoss,   // "on_audio_focus_loss"  返回 false 阻止默认暂停
    Destroy,          // "on_destroy"
};

inline constexpr size_t WindowEventCount = 16;

/** @brief 窗口事件 → JSON 名字串(反射调用依赖此表)。 */
PICTOR_CORE_API std::string_view windowEventName(EWindowEvent Event) noexcept;

/** @brief JSON 名字串 → 窗口事件; 未命中返回空。 */
PICTOR_CORE_API std::optional<EWindowEvent> windowEventFromName(std::string_view Name) noexcept;

// ---- 窗口音频配置(schema.audio) ----
struct UIAudioConfig
{
    std::string Bus{"master"};
    EAudioPolicy Policy{EAudioPolicy::Auto};
    float DuckVolume{0.25f};
    int32_t Priority{0};
    std::string Device;
    bool Muted{false};
    float Volume{1.0f};
};

// ---- 窗口描述(schema 字段全集; 字段名与 UIWindowLoader 字段表一致) ----
struct UIWindowSchema
{
    // 身份与注册
    std::string Key;                                // "key"
    std::string Title{"Window"};                    // "title"
    EWindowType WindowType{EWindowType::Normal};    // "window_type"
    bool Singleton{false};                          // "singleton"
    EOpenMode OpenModeDefault{EOpenMode::New};      // "open_mode_default"
    EWindowLifetime Lifetime{EWindowLifetime::Persistent};  // "lifetime"

    // 几何
    Vec2f Size{1280.0f, 720.0f};                    // "size"
    Vec2f Position{};                               // "position" ([0,0] = 引擎居中)
    Vec2f MinSize{};                                // "min_size"
    Vec2f MaxSize{};                                // "max_size"
    int32_t Zorder{1};                              // "zorder"
    int32_t Monitor{-1};                            // "monitor"
    bool RestoreGeometry{true};                     // "restore_geometry"
    std::string LayoutProfile{"default"};           // "layout_profile"

    // 外观与状态
    bool Minimizable{true};                         // "minimizable"
    bool Maximizable{true};                         // "maximizable"
    bool Fullscreen{false};                         // "fullscreen"
    bool Resizable{true};                           // "resizable"
    bool Moveable{false};                           // "moveable"
    bool Modal{false};                              // "modal"
    bool Closable{true};                            // "closable"
    bool Focusable{true};                           // "focusable"
    bool Active{true};                              // "active"
    bool AlwaysOnTop{false};                        // "always_on_top"
    bool Transparent{false};                        // "transparent"
    bool Visible{true};                             // "visible"
    bool Decorated{true};                           // "decorated"
    EWindowAnimation ShowAnimation{EWindowAnimation::None};  // "show_animation"
    EWindowAnimation HideAnimation{EWindowAnimation::None};  // "hide_animation"
    float AnimationDuration{0.15f};                 // "animation_duration"
    bool ActivateOnShow{true};                      // "activate_on_show"

    // 外观(数据型; 经 applyWindowSchema 直译到底层 GenericWindow)
    float Opacity{1.0f};                            // "opacity" (0..1)
    Vec2f AspectRatio{};                            // "aspect-ratio" ([min,max]; [0,0]=不限)
    std::string Icon;                               // "icon" (图片资产名或路径)
    // "hittest-area": false | { drag, resize-border }; 缺省 = 整个窗口普通区域
    infra::WindowHitTestArea HitTestArea;           // "hittest-area" 对象内容
    bool HitTestAreaSpecified{false};               // 是否写了 "hittest-area"
    bool HitTestDisabled{false};                    // "hittest-area": false → 全窗口不命中

    // 层级与互斥
    std::string Group;                              // "group"
    std::vector<std::string> Tags;                  // "tags"
    bool Exclusive{false};                          // "exclusive"
    bool WorkspaceLock{false};                      // "workspace_lock"
    bool HitTestable{true};                         // "hit_testable"
    std::vector<std::string> AcceptsDrop;           // "accepts_drop"

    // 焦点
    EFocusPolicy FocusPolicy{EFocusPolicy::Click};          // "focus_policy"
    EActivationPolicy ActivationPolicy{EActivationPolicy::Auto};  // "activation_policy"
    bool RestoreFocus{true};                        // "restore_focus"
    bool TabCycle{true};                            // "tab_cycle"
    bool CloseOnEscape{false};                      // "close_on_escape"

    // 媒体
    UIAudioConfig Audio;                            // "audio"
    std::string FullscreenGroup;                    // "fullscreen_group"
    EMediaKeysScope MediaKeysScope{EMediaKeysScope::Focused};  // "media_keys_scope"

    // 子窗口(声明路径, 打开父窗口时级联创建)
    std::string Workspace;                          // "workspace"
    std::vector<std::string> ChildWindows;          // "child_windows"
    std::vector<std::string> OwnedWindows;          // "owned_windows"
    Vec2f ChildDefaultPosition{};                   // "child_default_position"
    Vec2f OwnedDefaultPosition{};                   // "owned_default_position"
    EChildrenLayout ChildrenLayout{EChildrenLayout::DontCare};  // "children_layout"

    // 事件处理器 id(索引 = EWindowEvent)
    std::array<StringId, WindowEventCount> EventHandlers{};

    // ---- setter(供 UIWindowLoader 字段表; 均为一对一映射) ----
    void setKey(std::string Value) { Key = std::move(Value); }
    void setTitle(std::string Value) { Title = std::move(Value); }
    void setWindowType(EWindowType Value) noexcept { WindowType = Value; }
    void setSingleton(bool Value) noexcept { Singleton = Value; }
    void setOpenModeDefault(EOpenMode Value) noexcept { OpenModeDefault = Value; }
    void setLifetime(EWindowLifetime Value) noexcept { Lifetime = Value; }
    void setSize(Vec2f Value) noexcept { Size = Value; }
    void setPosition(Vec2f Value) noexcept { Position = Value; }
    void setMinSize(Vec2f Value) noexcept { MinSize = Value; }
    void setMaxSize(Vec2f Value) noexcept { MaxSize = Value; }
    void setZorder(int32_t Value) noexcept { Zorder = Value; }
    void setMonitor(int32_t Value) noexcept { Monitor = Value; }
    void setRestoreGeometry(bool Value) noexcept { RestoreGeometry = Value; }
    void setLayoutProfile(std::string Value) { LayoutProfile = std::move(Value); }
    void setMinimizable(bool Value) noexcept { Minimizable = Value; }
    void setMaximizable(bool Value) noexcept { Maximizable = Value; }
    void setFullscreen(bool Value) noexcept { Fullscreen = Value; }
    void setResizable(bool Value) noexcept { Resizable = Value; }
    void setMoveable(bool Value) noexcept { Moveable = Value; }
    void setModal(bool Value) noexcept { Modal = Value; }
    void setClosable(bool Value) noexcept { Closable = Value; }
    void setFocusable(bool Value) noexcept { Focusable = Value; }
    void setActive(bool Value) noexcept { Active = Value; }
    void setAlwaysOnTop(bool Value) noexcept { AlwaysOnTop = Value; }
    void setTransparent(bool Value) noexcept { Transparent = Value; }
    void setVisible(bool Value) noexcept { Visible = Value; }
    void setDecorated(bool Value) noexcept { Decorated = Value; }
    void setShowAnimation(EWindowAnimation Value) noexcept { ShowAnimation = Value; }
    void setHideAnimation(EWindowAnimation Value) noexcept { HideAnimation = Value; }
    void setAnimationDuration(float Value) noexcept { AnimationDuration = Value; }
    void setActivateOnShow(bool Value) noexcept { ActivateOnShow = Value; }
    void setOpacity(float Value) noexcept { Opacity = Value; }
    void setAspectRatio(Vec2f Value) noexcept { AspectRatio = Value; }
    void setIcon(std::string Value) { Icon = std::move(Value); }
    void setGroup(std::string Value) { Group = std::move(Value); }
    void setTags(std::vector<std::string> Value) { Tags = std::move(Value); }
    void setExclusive(bool Value) noexcept { Exclusive = Value; }
    void setWorkspaceLock(bool Value) noexcept { WorkspaceLock = Value; }
    void setHitTestable(bool Value) noexcept { HitTestable = Value; }
    void setAcceptsDrop(std::vector<std::string> Value) { AcceptsDrop = std::move(Value); }
    void setFocusPolicy(EFocusPolicy Value) noexcept { FocusPolicy = Value; }
    void setActivationPolicy(EActivationPolicy Value) noexcept { ActivationPolicy = Value; }
    void setRestoreFocus(bool Value) noexcept { RestoreFocus = Value; }
    void setTabCycle(bool Value) noexcept { TabCycle = Value; }
    void setCloseOnEscape(bool Value) noexcept { CloseOnEscape = Value; }
    void setAudio(UIAudioConfig Value) { Audio = std::move(Value); }
    void setFullscreenGroup(std::string Value) { FullscreenGroup = std::move(Value); }
    void setMediaKeysScope(EMediaKeysScope Value) noexcept { MediaKeysScope = Value; }
    void setWorkspace(std::string Value) { Workspace = std::move(Value); }
    void setChildWindows(std::vector<std::string> Value) { ChildWindows = std::move(Value); }
    void setOwnedWindows(std::vector<std::string> Value) { OwnedWindows = std::move(Value); }
    void setChildDefaultPosition(Vec2f Value) noexcept { ChildDefaultPosition = Value; }
    void setOwnedDefaultPosition(Vec2f Value) noexcept { OwnedDefaultPosition = Value; }
    void setChildrenLayout(EChildrenLayout Value) noexcept { ChildrenLayout = Value; }
    // "events" 对象 → 事件处理器 id(复合字段, 经 applyWindowEvents).
    void setEventHandler(EWindowEvent Event, StringId HandlerId) noexcept
    {
        EventHandlers[static_cast<size_t>(Event)] = HandlerId;
    }
};

// ---- 运行时窗口对象(由 UIWindowManager 独占持有) ----
class PICTOR_CORE_API UIWindow
{
public:
    UIWindow(UIWindowSchema Schema, std::string Key, uint32_t Instance);
    ~UIWindow();

    UIWindow(UIWindow const&) = delete;
    UIWindow& operator=(UIWindow const&) = delete;

    // ---- 寻址 ----
    [[nodiscard]] std::string_view key() const noexcept { return KeyValue; }
    [[nodiscard]] uint32_t instance() const noexcept { return InstanceValue; }
    [[nodiscard]] std::string const& sourcePath() const noexcept { return SourcePath; }

    // ---- 描述(加载后只读; 运行时可变量走独立接口, 不写回 json) ----
    [[nodiscard]] UIWindowSchema const& schema() const noexcept { return SchemaValue; }

    // ---- 控件树 ----
    [[nodiscard]] UIRoot* root() noexcept { return WindowRoot.get(); }
    [[nodiscard]] UIRoot const* root() const noexcept { return WindowRoot.get(); }
    // 挂接加载出的控件树(内部创建 UIRoot 并以 schema.Size 初始化逻辑尺寸).
    void attachRoot(std::unique_ptr<Widget> RootWidget);

    // ---- 状态机(由 UIWindowManager 驱动) ----
    [[nodiscard]] EWindowState state() const noexcept { return StateValue; }
    // 显示语义: Shown 或 Maximized 均为可见状态(§1.1 状态机).
    [[nodiscard]] bool isShown() const noexcept
    {
        return StateValue == EWindowState::Shown || StateValue == EWindowState::Maximized;
    }
    [[nodiscard]] bool isActive() const noexcept { return ActiveFlag; }
    [[nodiscard]] bool isMaximizedState() const noexcept { return StateValue == EWindowState::Maximized; }
    [[nodiscard]] bool isMinimizedState() const noexcept { return StateValue == EWindowState::Minimized; }

    // ---- Z 序三元组 ----
    // Layer 由窗口自身状态推导(§1.4): 弹层类型 > 模态(激活期) > 置顶 > 普通.
    [[nodiscard]] EWindowLayer layer() const noexcept
    {
        if (SchemaValue.WindowType == EWindowType::Popup ||
            SchemaValue.WindowType == EWindowType::Tooltip)
        {
            return EWindowLayer::Overlay;
        }
        if (SchemaValue.Modal && ActiveFlag)
        {
            return EWindowLayer::Modal;
        }
        if (SchemaValue.AlwaysOnTop)
        {
            return EWindowLayer::Top;
        }
        return EWindowLayer::Normal;
    }
    [[nodiscard]] int32_t zorder() const noexcept { return ZorderValue; }
    [[nodiscard]] uint64_t createSequence() const noexcept { return CreateSequenceValue; }

    // ---- 几何 ----
    [[nodiscard]] Size size() const noexcept;
    [[nodiscard]] Point position() const noexcept { return PositionValue; }
    void setSize(Size Value) noexcept;
    void setPosition(Point Value) noexcept;

    // ---- 关系(由 UIWindowManager 维护) ----
    [[nodiscard]] UIWindow* parentWindow() const noexcept { return ParentWindow; }
    [[nodiscard]] std::vector<UIWindow*> const& childWindows() const noexcept { return ChildWindows; }
    [[nodiscard]] std::vector<UIWindow*> const& ownedWindows() const noexcept { return OwnedWindows; }

    // ---- 路由上下文(由 Router/代码注入; 运行时数据不进 json) ----
    [[nodiscard]] std::map<std::string, std::string> const& params() const noexcept { return Params; }
    void setParams(std::map<std::string, std::string> Value) { Params = std::move(Value); }
    [[nodiscard]] std::string const& routePath() const noexcept { return RoutePath; }
    void setRoutePath(std::string Value) { RoutePath = std::move(Value); }
    [[nodiscard]] std::string const& openerKey() const noexcept { return OpenerKey; }
    void setOpenerKey(std::string Value) { OpenerKey = std::move(Value); }

    // ---- 音频运行时状态(MediaRouter 维护) ----
    [[nodiscard]] bool isMuted() const noexcept { return AudioMuted; }
    void setMuted(bool Value) noexcept { AudioMuted = Value; }

    // ---- 事件分发 ----
    // 经 UIHandlerRegistry 调用 schema.events 注册的处理器;
    // 返回 false = 处理器阻止默认行为(Close/AudioFocusLoss)。
    bool fireEvent(EWindowEvent Event);

    // ---- 消息(WindowBus send 的目标) ----
    Delegate<void(UIBusMessage const&)> OnMessage;

private:
    friend class UIWindowManager;
    friend class UIApplication;
    friend class UIMediaRouter;

    UIWindowSchema SchemaValue;
    std::string KeyValue;
    std::string SourcePath;
    uint32_t InstanceValue{0};

    std::unique_ptr<UIRoot> WindowRoot;

    EWindowState StateValue{EWindowState::Created};
    int32_t ZorderValue{1};
    uint64_t CreateSequenceValue{0};
    Point PositionValue{};
    bool ActiveFlag{false};
    bool AudioMuted{false};

    UIWindow* ParentWindow{nullptr};
    std::vector<UIWindow*> ChildWindows;
    std::vector<UIWindow*> OwnedWindows;
    // 独占窗口最小化的其他窗口(关闭时恢复, §1.4).
    std::vector<UIWindow*> MinimizedByExclusive;

    std::map<std::string, std::string> Params;
    std::string RoutePath;
    std::string OpenerKey;
};

} // namespace caelum::ui
