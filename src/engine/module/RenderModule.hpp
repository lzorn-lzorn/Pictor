#pragma once
// ============================================================================
// RenderModule.hpp — 渲染子模块: 把渲染子系统包装为 ISubModule 生命周期单元
// ============================================================================
//
// 生命周期角色:
//   * registerSubsystems: 注册 RendererSubsystem(窗口 + RHI + 渲染服务),
//     所有权转移给引擎; 子系统完成初始化后即"渲染服务就绪";
//   * tick: 事件轮询(退出请求经值通道带出)→ 采集帧输入快照 → 交换链重建.
//     本模块是帧驱动链的第一环 —— ui / game 依赖本模块的帧输入与交换链状态
//     (经注册表 find("renderer") 跨模块接线).

#include <expected>

#include <infra/task/TaskError.hpp>

#include <engine/Engine.hpp>
#include <engine/module/ISubModule.hpp>

namespace pictor {

class RendererSubsystem;

// 渲染子模块
class RenderModule final : public ISubModule {
public:
    explicit RenderModule(EngineConfig const& InConfig);

    std::string_view name() const noexcept override { return "renderer"; }

    void registerSubsystems(ISubsystemRegistry& Registry) override;

    std::expected<void, infra::TaskError> onInitialize() override { return {}; }
    std::expected<void, infra::TaskError> onPostInitialize(ISubsystemRegistry& /*Registry*/) override {
        return {};
    }

    std::expected<void, infra::TaskError> tick(float DeltaSeconds) override;

    void onPreShutdown() noexcept override {}
    void onShutdown() noexcept override {}

private:
    EngineConfig Config;
    RendererSubsystem* Subsystem = nullptr;   // 所有权在引擎注册表; 此处仅访问
};

} // namespace pictor
