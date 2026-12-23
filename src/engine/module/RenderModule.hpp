#pragma once
// ============================================================================
// RenderModule.hpp — 渲染子模块: 把渲染子系统包装为 ISubModule 生命周期单元
// ============================================================================
//
// 生命周期角色:
//   * registerSubsystems: 注册 RendererSubsystem(mirfak 渲染服务), 所有权
//     转移给引擎; 窗口/事件/RHI 已由 InfraDriver 就绪;
//   * tick: 帧输入采集(底座事件泵)→ 退出请求经值通道带出 → resize 投递
//     渲染线程(W4: 帧首消费重建交换链)。本模块是帧驱动链的第一环 —— ui /
//     game 依赖本模块的帧输入与交换链状态(经注册表 find("renderer") 跨模块接线)。

#include <cstdint>
#include <expected>

#include <infra/launcher/driver/InfraDriver.hpp>
#include <infra/task/TaskError.hpp>

#include <engine/module/ISubModule.hpp>

namespace pictor {

class RendererSubsystem;

// 渲染子模块
class RenderModule final : public ISubModule {
public:
    explicit RenderModule(infra::InfraDriver& InDriver);

    std::string_view name() const noexcept override { return "renderer"; }

    void registerSubsystems(ISubsystemRegistry& Registry) override;

    std::expected<void, infra::TaskError> onInitialize() override { return {}; }
    std::expected<void, infra::TaskError> onPostInitialize(ISubsystemRegistry& /*Registry*/) override {
        return {};
    }

    std::expected<void, infra::TaskError> tick(float DeltaSeconds) override;

    // W4: 全局关闭前广播(先于子系统逆拓扑关闭)即停渲染线程 —— ui 子系统
    // 关闭时拆纹理(UIRenderer 属渲染线程), 必须保证渲染线程已 join, 无并发录制。
    void onPreShutdown() noexcept override;
    void onShutdown() noexcept override {}

private:
    infra::InfraDriver& Driver;
    RendererSubsystem* Subsystem = nullptr;   // 所有权在引擎注册表; 此处仅访问

    // P1-4 重建/跳过策略状态(主线程 tick 独占):
    float    DeviceLostCooldown{0.0f};        // 设备丢失重建冷却(≥1s 才重试)
    uint32_t ConsecutiveSkips{0};             // 连续 Skipped 帧计数(OutOfDate 自愈)
    uint32_t LastResizeWidth{0};              // 上次 resize 事件尺寸(拖拽期重复事件去重)
    uint32_t LastResizeHeight{0};
    bool     EverRendered{false};             // 是否已观察到 Rendered 状态(首帧前
                                              // Skipped 为初始值, 不得计入自愈计数
                                              // —— 否则启动即误触发一次 resize)
};

} // namespace pictor
