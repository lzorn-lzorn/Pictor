// IMonitorManager.hpp — 显示器子模块接口: 多显示器枚举 / DPI / 显示模式.
//
// 职责: 显示器注册表(MonitorRef 前端分配, 热插拔即失效)、属性快照与
// 显示模式管理. 多显示器坐标约定: Bounds/WorkArea 使用虚拟桌面逻辑坐标,
// 引擎 UI 只用窗口本地坐标, 显示器坐标仅用于窗口摆放与全屏目标选择.

#pragma once

#include <infra/math/Geometry.hpp>
#include <infra/platform/PlatformTypes.hpp>

#include <string>
#include <vector>

namespace infra {

// ============================ 描述与状态 ===================================

/**
 * @brief 显示模式(分辨率 × 刷新率).
 */
struct DisplayMode {
    uint32_t Width{0};
    uint32_t Height{0};
    uint32_t RefreshHz{0};

    bool operator==(DisplayMode const&) const = default;
};

/**
 * @brief 显示器属性快照.
 * @note WorkArea 已扣除系统任务栏/Dock; Cutout 为刘海/挖孔区域(可选能力).
 */
struct MonitorProperties {
    Rectangle  Bounds{};       ///< 完整显示区域(虚拟桌面逻辑坐标)
    Rectangle  WorkArea{};     ///< 可用工作区(已扣除系统栏)
    float      DpiScale{1.0f};
    uint32_t   RefreshHz{60};
    bool       Hdr{false};
    bool       Primary{false};
    bool       HasCutout{false};
    Rectangle  Cutout{};
    std::string Name;          ///< 显示器名称(UTF-8, 可能为空)

    /**
     * @brief 逐字段相等(对账差异检测用); infra::Rectangle 无默认比较, 手写展开.
     */
    bool operator==(MonitorProperties const& Other) const {
        return Bounds.X == Other.Bounds.X && Bounds.Y == Other.Bounds.Y &&
               Bounds.Width == Other.Bounds.Width && Bounds.Height == Other.Bounds.Height &&
               WorkArea.X == Other.WorkArea.X && WorkArea.Y == Other.WorkArea.Y &&
               WorkArea.Width == Other.WorkArea.Width && WorkArea.Height == Other.WorkArea.Height &&
               DpiScale == Other.DpiScale && RefreshHz == Other.RefreshHz &&
               Hdr == Other.Hdr && Primary == Other.Primary &&
               HasCutout == Other.HasCutout &&
               Cutout.X == Other.Cutout.X && Cutout.Y == Other.Cutout.Y &&
               Cutout.Width == Other.Cutout.Width && Cutout.Height == Other.Cutout.Height &&
               Name == Other.Name;
    }
};

// ============================ 接口 =========================================

/**
 * @brief 显示器管理器: 枚举、主显示器、属性查询与显示模式管理.
 * @note 线程契约: 全部调用须在主线程. 显示器热插拔由前端在 pump 期间
 *       自动对账(reconcile), 并发出 MonitorConnected / MonitorDisconnected /
 *       MonitorPropertiesChanged 事件.
 */
class IMonitorManager {
public:
    virtual ~IMonitorManager() = default;

    /// @brief 当前显示器数量; headless(无显示器)环境为 0, 移动端为 1.
    [[nodiscard]] virtual uint32_t getCount() const noexcept = 0;

    /// @brief 主显示器; 无显示器返回 InvalidMonitor.
    [[nodiscard]] virtual MonitorRef getPrimaryMonitor() const noexcept = 0;

    /// @brief 窗口当前所在显示器(窗口跨屏时以系统判定为准); 未知返回 InvalidMonitor.
    [[nodiscard]] virtual MonitorRef getMonitorOfWindow(WindowRef Window) const noexcept = 0;

    /// @brief 句柄是否仍有效(热插拔移除后即失效).
    [[nodiscard]] virtual bool isMonitorValid(MonitorRef Monitor) const noexcept = 0;

    /**
     * @brief 获取显示器属性快照.
     * @param Monitor 显示器句柄
     * @return 属性快照; 句柄无效返回默认值并设置 lastError.
     */
    [[nodiscard]] virtual MonitorProperties getProperties(MonitorRef Monitor) const noexcept = 0;

    /**
     * @brief 获取显示器支持的显示模式列表.
     * @param Monitor 显示器句柄
     * @return 模式列表; 句柄无效或后端不支持时为空并设置 lastError.
     */
    [[nodiscard]] virtual std::vector<DisplayMode> getDisplayModes(MonitorRef Monitor) const noexcept = 0;

    /**
     * @brief 设置显示模式(桌面端; 通常需独占全屏窗口, 否则返回 Unsupported).
     * @param Monitor 显示器句柄
     * @param Mode 目标模式
     * @return 设置成功返回 true.
     */
    virtual bool setDisplayMode(MonitorRef Monitor, DisplayMode const& Mode) noexcept = 0;

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& lastError() const noexcept = 0;
};

} // namespace infra
