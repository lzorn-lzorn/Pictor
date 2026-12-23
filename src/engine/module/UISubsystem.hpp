#pragma once
// ============================================================================
// UISubsystem.hpp — UI 子系统(caelum::ui::UIRoot 的引擎生命周期壳)
// ============================================================================
//
// 从 UIModule.cpp 提出独立头: 供跨模块接线(gameplay 经注册表取 UIRoot)
// 使用; 注册/所有权仍在 UIModule(注册表持有).
//
// A 方案接线: 引擎上层(本类)绑定平台主窗口(infra GenericWindow)——
//   * applyWindowSchema: 窗口文件的 schema 机制(title/size/min-max/层级/
//     zorder/置顶/可调/装饰等)翻译为平台窗口属性(GenericWindow 承载);
//   * routePlatformEvent: 平台事件(键盘/文本/拖放/焦点)翻译进 UIRoot
//     路由层(指针事件由 UIModule::tick 既有路径处理);
//   * OnDropFiles: 文件拖放回调(上层订阅; 桌面"拖入即打开"入口).

#include <expected>
#include <memory>
#include <string>
#include <vector>

#include <infra/platform/IGenericWindow.hpp>
#include <infra/platform/PlatformEvent.hpp>
#include <infra/task/TaskError.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/UIWindow.hpp>

#include <engine/initializer/EngineSubsystem.hpp>

namespace caelum::ui {
class UIRoot;
}

namespace pictor::mirfak::ui {
struct UIDrawList;
}

namespace pictor {

class UISubsystem final : public IEngineSubsystem {
public:
    // 析构放 UIModule.cpp(Root.hpp 完整类型处)定义: unique_ptr<UIRoot> 的
    // 销毁只在单一 TU 实例化, 避免注册表(Initializer)销毁时缺完整类型.
    ~UISubsystem() override;

    std::string_view name() const noexcept override { return "ui"; }

    // UI 线程禁锢(§15.3): UIRoot/Dispatcher 断言主线程 —— onInitialize 必须
    // 在主线程执行(与 renderer 同线程), 否则线程 ID 检查在 tick 时崩溃.
    infra::ENamedThread affinity() const noexcept override { return infra::ENamedThread::Main; }

    void declare(DependencyBuilder& Deps) override;

    std::expected<void, infra::TaskError> onInitialize(infra::JobContext& Ctx) override;

    void onShutdown() noexcept override;

    // 跨模块接线口: gameplay 经此取得 UIRoot(树挂接/事件订阅/帧推进).
    [[nodiscard]] caelum::ui::UIRoot& root() noexcept { return *Root; }

    // 本帧保留模式绘制列表(经 caelum→mirfak 后端平移; Game 提交渲染服务).
    [[nodiscard]] mirfak::ui::UIDrawList& retainedDrawList() noexcept;

    // 设备重建完成后的纹理重注册(评审 P1-1 遗留接线; UIModule 检测到
    // DeviceLost → 恢复的边沿时调用): 后端重绑新 UIRenderer + 清空旧句柄
    // 映射 → 字形图集缓存作废 → 全树控件纹理失效重传(下一帧惰性重建).
    void onDeviceRecovered() noexcept;

    // ---- 平台绑定(A 方案: 上层绑定底层 GenericWindow) ----

    /**
     * @brief 绑定平台主窗口(引擎启动后调用一次; 窗口管理器为底座所有).
     * @param Window 主窗口句柄
     * @param Manager 窗口管理器(GenericWindow 对象注册表)
     */
    void bindMainWindow(infra::WindowRef Window, infra::IWindowManager& Manager);

    /**
     * @brief 把窗口 schema 机制应用到平台窗口(title/size/min-max/zorder/
     *        置顶/可调/装饰等; 规格: 缺省字段由引擎决定, 显式字段生效).
     * @param Schema 窗口描述(schema 字段全集)
     */
    void applyWindowSchema(caelum::ui::UIWindowSchema const& Schema);

    /**
     * @brief 平台事件 → UI 层翻译(键盘/文本输入/拖放/焦点; 指针由 tick 既有
     *        路径处理). 引擎每帧对本帧平台事件逐一调用.
     */
    void routePlatformEvent(infra::PlatformEvent const& Event);

    // 文件拖放回调(拖入文件路径列表; 桌面"打开文件"入口).
    caelum::Delegate<void(std::vector<std::string> const&)> OnDropFiles;

private:
    std::unique_ptr<caelum::ui::UIRoot> Root;
    struct Impl;                       // caelum↔mirfak 渲染后端(文字服务在 caelum FontService)
    std::unique_ptr<Impl> Pimpl;
    infra::WindowRef MainWindow{infra::InvalidWindow};
    infra::IWindowManager* WindowManager{nullptr};
};

} // namespace pictor
