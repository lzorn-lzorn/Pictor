#pragma once
// ============================================================================
// UISubsystem.hpp — UI 子系统(caelum::ui::UIRoot 的引擎生命周期壳)
// ============================================================================
//
// 从 UIModule.cpp 提出独立头: 供跨模块接线(gameplay 经注册表取 UIRoot)
// 使用; 注册/所有权仍在 UIModule(注册表持有).
//
// 帧驱动(见 UIModule::tick): 逻辑尺寸注入 → 帧输入翻译 → 计时推进 →
// 绘制列表重建 → 延迟销毁队列清空。渲染侧(IUIRenderer 引擎实现,
// 设计文档 M2b)待建 —— 当前 UIRoot 只产出绘制列表, 待接 mirfak 后
// 演示 UI 从立即模式迁移到保留模式。

#include <expected>
#include <memory>

#include <infra/task/TaskError.hpp>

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

private:
    std::unique_ptr<caelum::ui::UIRoot> Root;
    struct Impl;                       // caelum↔mirfak 渲染后端(文字服务在 caelum FontService)
    std::unique_ptr<Impl> Pimpl;
};

} // namespace pictor
