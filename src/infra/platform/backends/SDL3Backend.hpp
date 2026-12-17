// SDL3Backend.hpp — SDL3 底座后端工厂.
//
// SDL3 是当前 Windows / macOS / Linux 的默认底座; 未来 Windows / macOS
// 切换原生后端(Win32Backend / CocoaBackend)时, 只替换 AppInitDescriptor::
// Backend 的注入实例, 引擎代码零改动. SDL 头文件只出现在 SDL3Backend.cpp,
// 不进入公共头 —— 平台无关性由构建结构保证(见 platform/CMakeLists.txt:
// PlatformCore 不链接 SDL, 仅 PlatformSDL3 链接).

#pragma once

#include <infra/platform/IApplicationBackend.hpp>

#include <memory>

namespace infra::platform {

/**
 * @brief 创建 SDL3 底座后端.
 * @return 后端实例; 交给 AppInitDescriptor::Backend 使用.
 */
[[nodiscard]] std::unique_ptr<IApplicationBackend> createSdl3Backend();

} // namespace infra::platform
