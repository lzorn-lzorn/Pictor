#pragma once
// ============================================================================
// GameModule.hpp — 游戏子模块: 把 Game 包装为 ISubModule 生命周期单元
// ============================================================================
//
// 生命周期角色:
//   * registerSubsystems: 注册 GameplaySubsystem(Stage::Gameplay, 硬依赖
//     renderer —— 保证窗口 / RHI / mirfak 渲染服务已就绪), 其内部拉起 Game;
//   * onPostInitialize: 跨模块接线 —— 取得渲染子系统的帧输入快照来源;
//   * tick: 每帧把帧输入快照翻译为 GameInput, 驱动 Game 的逻辑更新 /
//     UI 构建 / 提交渲染;
//   * 未来 game 迁出为独立 DLL 时, 本类即 game.dll 的模块入口
//     (PICTOR_IMPLEMENT_SUBMODULE(GameModule)).

#include <expected>

#include <infra/task/TaskError.hpp>

#include <engine/module/ISubModule.hpp>

namespace pictor {

class GameplaySubsystem;
class RendererSubsystem;

// 游戏子模块
class GameModule final : public ISubModule {
public:
    std::string_view name() const noexcept override { return "game"; }

    void declareDependencies(ModuleDependencyBuilder& Deps) override;

    void registerSubsystems(ISubsystemRegistry& Registry) override;

    std::expected<void, infra::TaskError> onInitialize() override { return {}; }
    std::expected<void, infra::TaskError> onPostInitialize(ISubsystemRegistry& Registry) override;

    std::expected<void, infra::TaskError> tick(float DeltaSeconds) override;

    void onPreShutdown() noexcept override {}
    void onShutdown() noexcept override {}

private:
    GameplaySubsystem* Gameplay = nullptr;    // 所有权在引擎注册表
    RendererSubsystem* RendererSub = nullptr; // 帧输入来源(渲染模块, 跨模块接线)
};

} // namespace pictor
