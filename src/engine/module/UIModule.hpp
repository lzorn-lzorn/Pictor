#pragma once
// ============================================================================
// UIModule.hpp — UI 子模块: 把 caelum UI 框架包装为 ISubModule 生命周期单元
// ============================================================================
//
// 生命周期角色:
//   * registerSubsystems: 注册 UISubsystem(持有 caelum::ui::UIRoot,
//     Stage::Presentation, 硬依赖 renderer —— 逻辑尺寸来自交换链);
//   * tick: 每帧注入逻辑尺寸(交换链像素, DPI=1 约定)→ 帧输入翻译为
//     UIPointerEvent 注入 → 计时推进 → 绘制列表重建 → 清空延迟销毁队列;
//   * 渲染侧(IUIRenderer 引擎实现, 设计文档 M2b)待建 —— 当前 UIRoot 只产出
//     绘制列表, 演示 UI 仍由 mirfak::ui 承接(Game 内部), 待接入后迁移.

#include <cstdint>
#include <expected>

#include <infra/task/TaskError.hpp>

#include <engine/module/ISubModule.hpp>

namespace pictor {

class RendererSubsystem;
class UISubsystem;

// UI 子模块
class UIModule final : public ISubModule {
public:
    std::string_view name() const noexcept override { return "ui"; }

    void declareDependencies(ModuleDependencyBuilder& Deps) override;

    void registerSubsystems(ISubsystemRegistry& Registry) override;

    std::expected<void, infra::TaskError> onInitialize() override { return {}; }
    std::expected<void, infra::TaskError> onPostInitialize(ISubsystemRegistry& Registry) override;

    std::expected<void, infra::TaskError> tick(float DeltaSeconds) override;

    void onPreShutdown() noexcept override {}
    void onShutdown() noexcept override {}

private:
    UISubsystem* Ui = nullptr;                // 所有权在引擎注册表
    RendererSubsystem* RendererSub = nullptr; // 帧输入来源(渲染模块, 跨模块接线)
    uint64_t EventSequence = 0;               // UIPointerEvent 序列号(每次事件递增)
    uint64_t UIModuleFrameIndex = 0;          // 周期诊断计数
    bool WasDeviceLost = false;               // 设备丢失→恢复边沿检测(评审 P1-4)
};

} // namespace pictor
