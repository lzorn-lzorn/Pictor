// NullBackend.hpp — headless 后端工厂(无窗口 / 无显示器 / 无泵).
//
// NullBackend 服务于无图形环境的 CI 与服务器: 窗口"创建成功"但不产生
// 任何系统对象(原生句柄为 Null 标签), 显示器数量为 0, 事件只能由
// IEventSource::post 注入. 它是"窗口模块边界正确性"的验证标准 ——
// 引擎其余部分(事件系统/逻辑)在无窗口环境下必须照常工作.

#pragma once

#include <infra/platform/IApplicationBackend.hpp>

#include <memory>

namespace infra::platform {

/**
 * @brief 创建 headless 后端.
 * @return 后端实例; 交给 AppInitDescriptor::Backend 使用.
 */
[[nodiscard]] std::unique_ptr<IApplicationBackend> createNullBackend();

} // namespace infra::platform
