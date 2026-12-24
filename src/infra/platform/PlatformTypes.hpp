#pragma once

#include <infra/math/Geometry.hpp>   // Rectangle(WindowHitTestArea)

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace infra {

// ============================ 键盘键位 =====================================
// 平台无关的逻辑键位词汇(游戏相机控制等"按住的键"状态查询用)。后端在翻译
// 原始键事件时把平台键码映射为本枚举(见各后端实现); 引擎/游戏层只消费
// EKey, 不感知 SDL/Win32/Cocoa 键码。键值恒 < 128, 可用 KeyMask 位掩码
// 高效表达"按住的键集合"(见 launcher/driver/InfraDriver.hpp::FrameInputState)。

enum class EKey : uint8_t {
    None = 0,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
    Space, Enter, Escape, Tab, Backspace,
    ShiftLeft, ShiftRight, ControlLeft, ControlRight, AltLeft, AltRight,
    Up, Down, Left, Right,
    Count,
};

/** @brief "按住的键"位掩码(≤128 键; 位 = static_cast<uint8_t>(EKey))。 */
using KeyMask = std::array<uint64_t, 2>;

/** @brief 位掩码按键查询(掩码位未置 → false)。 */
[[nodiscard]] constexpr bool hasKey(KeyMask const& Mask, EKey Key) noexcept
{
    uint8_t const Bit = static_cast<uint8_t>(Key);
    if (Bit >= 128) {
        return false;
    }
    uint64_t const Word = Mask[Bit / 64];
    return (Word & (uint64_t{1} << (Bit % 64))) != 0;
}

/** @brief 位掩码置位/清除(后端翻译器内部使用)。 */
constexpr void setKey(KeyMask& Mask, EKey Key, bool Held) noexcept
{
    uint8_t const Bit = static_cast<uint8_t>(Key);
    if (Bit >= 128) {
        return;
    }
    if (Held) {
        Mask[Bit / 64] |= uint64_t{1} << (Bit % 64);
    } else {
        Mask[Bit / 64] &= ~(uint64_t{1} << (Bit % 64));
    }
}

// ============================ 不透明句柄 ===================================
// 全部为前端(平台无关实现)分配的值语义句柄, 后端不感知其含义;
// 窗口/呈现面句柄在对象销毁后立即失效, 显示器句柄在热插拔后失效.

/// 窗口句柄; InvalidWindow 表示无效句柄.
using WindowRef = uint32_t;

/// 显示器句柄; 热插拔后旧句柄失效(以 MonitorDisconnected 事件通知).
using MonitorRef = uint32_t;

/// 呈现面句柄; 交换链的前端身份, 与 RHI 侧对象一一对应.
using SurfaceRef = uint32_t;

/// 输入设备唯一 id(键盘/鼠标/触摸/笔/手柄); 跨后端、热插拔稳定.
using DeviceId = uint64_t;

/// 事件时间戳: 单调时钟微秒(与墙上时钟无关, 用于排序与回放).
using EventStamp = uint64_t;

constexpr WindowRef  InvalidWindow  = 0xFFFFFFFFu;
constexpr MonitorRef InvalidMonitor = 0xFFFFFFFFu;
constexpr SurfaceRef InvalidSurface = 0xFFFFFFFFu;
constexpr DeviceId   InvalidDevice  = 0;

// ============================ 平台后端种类 =================================

/**
 * @brief 平台后端种类; 运行时可知当前生效的后端(能力查询与降级依据).
 * @note 引擎核心只透传与比较本枚举; 按 Kind 解释 Handle 是 RHI 各后端的职责.
 */
enum class EBackendKind : uint8_t {
    Null,     ///< 无窗口/无显示器的 headless 后端(CI / 服务器)
    Mock,     ///< 可脚本化的模拟后端(单元测试)
    SDL3,     ///< SDL3 底座后端(当前 Windows / macOS / Linux 的默认实现)
    Win32,    ///< Windows 原生后端(HWND)
    Cocoa,    ///< macOS 原生后端(NSWindow / NSView)
    X11,      ///< X11 原生后端
    Wayland,  ///< Wayland 原生后端
    Android,  ///< Android 原生后端(ANativeWindow)
    IOS,      ///< iOS 原生后端(UIView / CAMetalLayer)
};

/**
 * @brief 平台原生窗口句柄: 带标签的联合, 供 RHI 创建 surface.
 * @note RHI 按 Backend 标签解释 Handle(HWND / NSWindow* / SDL_Window* /
 *       ANativeWindow* ...); 引擎核心只做比较与透传, 不解引用.
 */
struct NativeWindowHandle {
    EBackendKind Backend{EBackendKind::Null};
    void        *Handle{nullptr};  ///< 平台原生句柄(语义由 Backend 决定)
    uint64_t     Extra{0};         ///< 附加上下文(如 Win32 的 HINSTANCE)
};

// ============================ 能力标志 =====================================

/**
 * @brief 当前后端的运行时能力; 引擎据此做降级与分支.
 * @note 编译期宏(PLATFORM_*)只回答"构建目标", 本结构回答"当前环境能做什么",
 *       例如同一二进制既可跑在有窗口桌面、也可跑在 headless CI.
 */
struct AppCapabilities {
    EBackendKind Backend{EBackendKind::Null};
    uint32_t     ApiVersion{0};

    bool MultiWindow{false};    ///< 是否支持多窗口
    bool PerMonitorDpi{false};  ///< 是否支持 per-monitor DPI 缩放
    bool Hdr{false};            ///< 是否支持 HDR 显示器
    bool DisplayCutout{false};  ///< 是否能上报显示器刘海/挖孔区域

    bool SafeAreaInsets{false};    ///< 是否支持窗口安全区(移动端刘海/系统栏)
    bool KeyboardInsets{false};    ///< 是否支持软键盘遮挡区上报

    bool Ime{false};               ///< 是否支持输入法组合会话
    bool ClipboardImage{false};    ///< 是否支持图片剪贴板
    bool CustomCursor{false};      ///< 是否支持自定义光标图像
    bool PointerWarp{false};       ///< 是否支持光标跳转(桌面)

    bool Touch{false};             ///< 是否存在触摸输入设备
    bool Pen{false};               ///< 是否存在笔输入设备
    bool MultiTouch{false};        ///< 是否支持多点触控

    bool NativePump{false};        ///< 是否存在原生消息泵(桌面有, 移动端事件由回调推入)
    bool SuspendResume{false};     ///< 是否会被系统挂起/恢复(移动端)

    bool FontEnumeration{false};   ///< 是否支持系统字体枚举
    bool FontMatching{false};      ///< 是否支持家族/字重/样式匹配(含系统回退)
    bool FontFallbackChain{false}; ///< 是否支持语言级回退链
    bool VariableFonts{false};     ///< 是否能识别可变字体

    // ---- 窗口能力(能力缺失时前端策略仍生效, 仅视觉/原生语义降级) ----
    bool WindowButtonControl{false}; ///< 是否支持最小化/最大化/关闭按钮的原生开关
    bool TransparentWindow{false};   ///< 是否支持透明窗口(仅创建期)
    bool WindowModal{false};         ///< 是否支持原生模态窗口
    bool WindowHitTestRegions{false}; ///< 是否支持命中测试区域(drag/resize 边框)
    bool WindowShaped{false};        ///< 是否支持不规则形状窗口
    bool WindowDarkTitlebar{false};  ///< 是否支持深色标题栏
    bool WindowTaskbarProgress{false}; ///< 是否支持任务栏进度
};

// ============================ 状态码与错误 =================================

/**
 * @brief 平台操作返回码; 全部运行时错误均以本枚举 + lastError() 文本表达.
 * @note 跨后端边界不抛异常(移动端回调跨语言边界), 调用方按 Code 分支处理.
 */
enum class EStatus : uint8_t {
    Ok = 0,          ///< 成功
    Error,           ///< 平台/后端错误(细节见 Message)
    Unsupported,     ///< 当前平台/后端不支持该操作
    InvalidArgument, ///< 参数无效(编译期无法约束的运行时输入)
    InvalidHandle,   ///< 句柄无效(已销毁或从未存在)
    NotInitialized,  ///< 平台尚未初始化
};

/**
 * @brief 最近一次失败的结构化错误(各管理器独立维护).
 * @note 成功的操作不修改本结构; Message 为 UTF-8 可读文本, 可直接落日志.
 */
struct PlatformError {
    EStatus     Code{EStatus::Ok};
    std::string Message;
};

// ============================ 应用生命周期 =================================

/**
 * @brief 应用生命周期状态(桌面端只使用 Active / Inactive).
 */
enum class EAppLifecycle : uint8_t {
    Inactive,  ///< 未启动或不在前台
    Active,    ///< 前台运行
    Background,///< 后台(移动端可见性降低但未挂起)
    Suspended, ///< 系统挂起(移动端; 恢复时重新加载 GPU 资源)
};

// ============================ 安全区 =======================================

/**
 * @brief 窗口安全区边距(逻辑点, 窗口本地坐标): 刘海/圆角/状态栏/Home 指示条
 *        需要避让的区域; 桌面端恒为零.
 * @note 坐标系: 窗口本地逻辑点, 与方向无关; 旋转/折叠/分屏变化以
 *       SafeAreaChanged 事件通知.
 */
struct SafeAreaInsets {
    int32_t Top{0};
    int32_t Left{0};
    int32_t Bottom{0};
    int32_t Right{0};
};

/**
 * @brief 软键盘(IME)遮挡区(逻辑点, 窗口本地坐标); 桌面端恒为零.
 * @note 与 SafeAreaInsets 分离: 键盘是动态遮挡(随输入状态), 安全区是静态几何.
 */
struct KeyboardInsets {
    int32_t Top{0};
    int32_t Left{0};
    int32_t Bottom{0};
    int32_t Right{0};
};

// ============================ 窗口通用机制枚举(A 方案) ======================

/**
 * @brief 窗口层级(排序键 (Layer, ZOrder, CreateSeq) 的第一元).
 */
enum class EWindowLayer : uint8_t {
    Normal = 0,   // 普通窗口
    Top = 1,      // always-on-top
    Modal = 2,    // modal 激活期间
    Overlay = 3,  // 引擎内部弹层(下拉/菜单/Tooltip)
};

/**
 * @brief 焦点获取策略(窗口内控件级).
 */
enum class EFocusPolicy : uint8_t {
    Click,   // 按下即聚焦(桌面惯例)
    Hover,   // 悬停即聚焦
    None,    // 不获取键盘焦点
};

/**
 * @brief 激活策略(全局活跃窗口级).
 */
enum class EActivationPolicy : uint8_t {
    Always,  // 打开/显示即激活(可抢占)
    Auto,    // 无活跃窗口时才激活; 用户点击总是激活
    Never,   // 不主动激活; 用户手势优先
};

/**
 * @brief 窗口关系: Child 被父裁剪且级联关闭; Owned 生命周期绑定且
 *        zorder 强制 = 宿主 + 1(不接受配置).
 */
enum class EWindowRelationship : uint8_t {
    Top,     // 顶层窗口
    Child,   // 子窗口(被父裁剪)
    Owned,   // 持有窗口(生命周期绑定)
};

/**
 * @brief 窗口类型(创建期语义; 后端据此映射原生窗口类型标志).
 * Dialog 为纯语义(前端按类型做模态/关闭策略), Popup/Tooltip 在支持
 * 平台映射为原生弹层(不抢焦点、随父窗口)。
 */
enum class EWindowType : uint8_t {
    Normal,   // "Normal"
    Dialog,   // "Dialog"
    Popup,    // "Popup"
    Tooltip,  // "Tooltip"
};

/**
 * @brief 窗口命中测试区域类别(hit-test 判定结果; 与 SDL_HITTEST_* 同构).
 */
enum class EWindowHitZone : uint8_t {
    Normal,           // 普通区域(事件进入窗口内路由)
    Draggable,        // 拖动区域(按下可拖动整个窗口)
    ResizeTopLeft,
    ResizeTop,
    ResizeTopRight,
    ResizeRight,
    ResizeBottomRight,
    ResizeBottom,
    ResizeBottomLeft,
    ResizeLeft,
};

/**
 * @brief 窗口命中测试区域描述(窗口本地坐标; 供 hitTestWindow 与后端
 *        hit-test 回调消费).
 *
 * - 未设置(空 DragAreas 且 ResizeBorder==0)= 整个窗口 Normal;
 * - ResizeBorder > 0: 沿窗口四边与四角的 resize 带(宽度为该值);
 * - DragAreas: 显式可拖动矩形列表(DRAGGABLE 区域);
 * - 两者都不命中 → Normal.
 */
struct WindowHitTestArea {
    std::vector<Rectangle> DragAreas;   ///< 可拖动区域(窗口本地坐标)
    uint32_t               ResizeBorder{0};  ///< 边框 resize 带宽度; 0 = 无
};

/**
 * @brief 子窗口默认布局: 新子窗口被创建时其缺省位置的规则(由窗口管理器
 *        在创建 Child 关系窗口且未显式指定位置时消费).
 *
 * - None:                    就放在 child-default-position(相对父窗口左上角);
 * - DontCare:                交给引擎自己决定(当前与 None 同规则);
 * - FlexHorizontalLeft:      放在上一个被创建子窗口的左边, size.y = 父窗口的 size.y;
 * - FlexHorizontalRight:     放在上一个被创建子窗口的右边, size.y = 父窗口的 size.y;
 * - FlexVerticalTop:         放在上一个被创建子窗口的上面, size.x = 父窗口的 size.x;
 * - FlexVerticalBottom:      放在上一个被创建子窗口的下面, size.x = 父窗口的 size.x;
 * - TilingHorizontalLeft/Right: 网格布局, 水平延伸, 一行排满后换行;
 * - TilingVerticalTop/Bottom:   网格布局, 垂直延伸, 一列排满后换列.
 *
 * Tiling* 的网格按父窗口尺寸与当前子窗口数量计算格子大小(行列数取
 * ceil(sqrt(N))), 保证整组格子恰好铺满父窗口大小, 不会被裁剪.
 */
enum class EChildrenLayout : uint8_t {
    None,
    DontCare,
    FlexHorizontalLeft,
    FlexHorizontalRight,
    FlexVerticalTop,
    FlexVerticalBottom,
    TilingHorizontalLeft,
    TilingHorizontalRight,
    TilingVerticalTop,
    TilingVerticalBottom,
};

/**
 * @brief 窗口对象状态机.
 */
enum class EGenericWindowState : uint8_t {
    Created, Shown, Hidden, Minimized, Maximized, Closing, Closed,
};

} // namespace infra
