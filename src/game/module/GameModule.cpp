//
// GameModule.cpp — 游戏子模块实现(Game 的拉起 / 帧驱动)
//

#include <game/module/GameModule.hpp>

#include <engine/module/UISubsystem.hpp>
#include <engine/renderer/RendererSubsystem.hpp>

#include <game/Game.hpp>

#include <caelum/Root.hpp>   // Game 持有 unique_ptr<Widget>: 析构需完整类型

#include <memory>

namespace pictor {

// 游戏子系统: 引擎初始化末段拉起 Game(渲染资源创建 + 帧逻辑).
// 定义与 GameModule.hpp 的前置声明一致; 本 TU 之外的可见性无关紧要.
class GameplaySubsystem final : public IEngineSubsystem {
public:
    std::string_view name() const noexcept override { return "gameplay"; }

    void declare(DependencyBuilder& Deps) override {
        Deps.inStage(EStage::Gameplay);
        // Game 的渲染资源依赖 RHI 系统就绪(由 renderer 子系统负责启动)
        Deps.require("renderer", EReadiness::FullyReady);
    }

    std::expected<void, infra::TaskError> onInitialize(infra::JobContext& /*Ctx*/) override {
        Game = std::make_unique<pictor::Game>();
        if (!Game->initialize()) {
            Game->shutdown();   // 失败路径自清理(该节点不进入 Done, 回滚不会回调 onShutdown)
            Game.reset();
            return std::unexpected(infra::makeScopeFailedError("Game 初始化失败"));
        }
        return {};
    }

    void onShutdown() noexcept override {
        Game->shutdown();       // 逆拓扑保证先于 renderer(即先于 RHI 关闭)执行
        Game.reset();
    }

    [[nodiscard]] pictor::Game& game() noexcept { return *Game; }

private:
    std::unique_ptr<pictor::Game> Game;
};

void GameModule::declareDependencies(ModuleDependencyBuilder& Deps) {
    // 模块级硬依赖: 渲染模块(帧输入 / 渲染服务)
    Deps.requireModule("renderer");
    // UI 模块: caelum UIRoot 已接入完整流程(JSON 建树 + 事件接线 + 帧推进)
    Deps.requireModule("ui");
}

void GameModule::registerSubsystems(ISubsystemRegistry& Registry) {
    auto Sub = std::make_unique<GameplaySubsystem>();
    Gameplay = Sub.get();                // 保留访问指针; 所有权随注册转移
    Registry.add(std::move(Sub));
}

std::expected<void, infra::TaskError> GameModule::onPostInitialize(ISubsystemRegistry& Registry) {
    // 跨模块接线: 帧输入来自渲染子系统的每帧快照
    RendererSub = static_cast<RendererSubsystem*>(Registry.find("renderer"));
    if (!RendererSub) {
        return std::unexpected(infra::makeScopeFailedError("game 依赖的 renderer 子系统缺失"));
    }
    // UI 接线: Game 挂接 UIRoot(加载 JSON 控件树并订阅事件)
    auto* UISub = static_cast<UISubsystem*>(Registry.find("ui"));
    if (!UISub) {
        return std::unexpected(infra::makeScopeFailedError("game 依赖的 ui 子系统缺失"));
    }
    Gameplay->game().setUIRoot(&UISub->root(), &UISub->retainedDrawList(), UISub);
    return {};
}

std::expected<void, infra::TaskError> GameModule::tick(float DeltaSeconds) {
    // 帧输入快照 → 引擎外壳注入的 GameInput(渲染模块每帧采集, 这里只读)
    render::MouseState const& Mouse = RendererSub->frameMouse();
    render::WindowMetrics const Metrics = RendererSub->windowMetrics();
    Gameplay->game().tick(DeltaSeconds, GameInput{
        .MouseX       = Mouse.X,
        .MouseY       = Mouse.Y,
        .LeftPressed  = Mouse.Pressed,
        .LeftHeld     = Mouse.Held,
        .ScreenWidth  = Metrics.LogicalWidth,
        .ScreenHeight = Metrics.LogicalHeight,
        .RightPressed = Mouse.RightPressed,
        .RightHeld    = Mouse.RightHeld,
        .RelX         = Mouse.RelX,
        .RelY         = Mouse.RelY,
        .HeldKeys     = Mouse.HeldKeys,
    });
    return {};
}

} // namespace pictor
