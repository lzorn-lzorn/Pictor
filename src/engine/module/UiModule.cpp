//
// UiModule.cpp — UI 子模块实现(caelum UiRoot 的注册 / 每帧驱动)
//

#include <engine/module/UiModule.hpp>

#include <engine/renderer/RendererSubsystem.hpp>

#include <infra/rhi/RhiSystem.hpp>

#include <caelum/Events.hpp>
#include <caelum/Root.hpp>

#include <memory>

namespace pictor {

// UI 子系统: caelum UiRoot 的创建/销毁(每帧驱动在 UiModule::tick).
// 定义与 UiModule.hpp 的前置声明一致; 本 TU 之外的可见性无关紧要.
class UiSubsystem final : public IEngineSubsystem {
public:
    std::string_view name() const noexcept override { return "ui"; }

    void declare(DependencyBuilder& Deps) override {
        Deps.inStage(EStage::Presentation);
        // 逻辑尺寸来自交换链(RHI 由 renderer 子系统启动)
        Deps.require("renderer", EReadiness::FullyReady);
    }

    std::expected<void, infra::TaskError> onInitialize(infra::JobContext& /*Ctx*/) override {
        Root = std::make_unique<caelum::ui::UiRoot>();
        return {};
    }

    void onShutdown() noexcept override {
        Root.reset();
    }

    [[nodiscard]] caelum::ui::UiRoot& root() noexcept { return *Root; }

private:
    std::unique_ptr<caelum::ui::UiRoot> Root;
};

void UiModule::declareDependencies(ModuleDependencyBuilder& Deps) {
    // 帧输入与逻辑尺寸来自渲染模块(模块级硬依赖, 加载顺序亦依赖)
    Deps.requireModule("renderer");
}

void UiModule::registerSubsystems(ISubsystemRegistry& Registry) {
    auto Sub = std::make_unique<UiSubsystem>();
    Ui = Sub.get();                      // 保留访问指针; 所有权随注册转移
    Registry.add(std::move(Sub));
}

std::expected<void, infra::TaskError> UiModule::onPostInitialize(ISubsystemRegistry& Registry) {
    // 跨模块接线: 帧输入来自渲染子系统的每帧快照
    RendererSub = static_cast<RendererSubsystem*>(Registry.find("renderer"));
    if (!RendererSub) {
        return std::unexpected(infra::makeScopeFailedError("ui 依赖的 renderer 子系统缺失"));
    }
    return {};
}

std::expected<void, infra::TaskError> UiModule::tick(float DeltaSeconds) {
    caelum::ui::UiRoot& Root = Ui->root();

    // ① 逻辑尺寸 = 交换链像素尺寸(窗口未设高 DPI, DPI=1 约定)
    Root.SetLogicalSize({
        static_cast<float>(rhi::RhiSystem::self().swapchainWidth()),
        static_cast<float>(rhi::RhiSystem::self().swapchainHeight()) });

    // ② 帧输入翻译(Renderer 快照 → UiPointerEvent; 主键归一化为 0)
    render::MouseState const& Mouse = RendererSub->frameMouse();
    if (Mouse.Pressed) {
        Root.ProcessPointerEvent({ .Action = caelum::ui::EPointerAction::Down,
                                   .X = Mouse.X, .Y = Mouse.Y,
                                   .Sequence = ++EventSequence });
    }
    if (Mouse.Released) {
        Root.ProcessPointerEvent({ .Action = caelum::ui::EPointerAction::Up,
                                   .X = Mouse.X, .Y = Mouse.Y,
                                   .Sequence = ++EventSequence });
    }
    Root.ProcessPointerEvent({ .Action = caelum::ui::EPointerAction::Move,
                               .X = Mouse.X, .Y = Mouse.Y,
                               .Sequence = ++EventSequence });

    // ③ 计时推进 → 失效消费 + 绘制列表重建 → 清空延迟销毁队列
    Root.Tick(DeltaSeconds);
    Root.Frame();
    Root.FlushPendingDestroy();
    return {};
}

} // namespace pictor
