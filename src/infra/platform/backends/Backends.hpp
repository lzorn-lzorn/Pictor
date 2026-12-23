// Backends.hpp — backends/ 统一头(A 方案 §3.2).
//
// 别的目录要"创建默认平台后端"只 include 本头: 编译期选择默认后端工厂 ——
// SDL3(默认) / Win32(_WIN32 且 PLATFORM_BACKEND_WIN32 开启) / Cocoa(__APPLE__)
// / Null(headless 构建)。换后端 = 换 AppInitDescriptor::Backend 注入实例,
// 引擎代码零改动。

#pragma once

#include <infra/platform/IApplicationBackend.hpp>

#include <memory>

namespace infra::platform {

#if defined(PICTOR_HEADLESS)
[[nodiscard]] std::unique_ptr<IApplicationBackend> createNullBackend();
#elif defined(_WIN32) && defined(PICTOR_BACKEND_WIN32)
[[nodiscard]] std::unique_ptr<IApplicationBackend> createWin32Backend();
#else
[[nodiscard]] std::unique_ptr<IApplicationBackend> createSdl3Backend();
#endif

// Cocoa 原生后端(预留声明; 实现尚未落地 —— 见 platform/CMakeLists 注释,
// 在落地前 __APPLE__ 默认后端仍为 SDL3, createDefaultBackend 见下).
#if defined(__APPLE__)
[[nodiscard]] std::unique_ptr<IApplicationBackend> createCocoaBackend();
#endif

/**
 * @brief 当前构建的默认后端(注入 AppInitDescriptor::Backend).
 * @note 运行时后端身份经 AppCapabilities::Backend 查询(EBackendKind);
 *       编译期平台身份经 GenericPlatform 的 EPlatformKind 查询.
 */
[[nodiscard]] inline std::unique_ptr<IApplicationBackend> createDefaultBackend() {
#if defined(PICTOR_HEADLESS)
    return createNullBackend();
#elif defined(_WIN32) && defined(PICTOR_BACKEND_WIN32)
    return createWin32Backend();
#else
    // __APPLE__ 在此分支: CocoaBackend 实现未落地前回退 SDL3(2026-12-23
    // 构建修复 —— 原样直切 Cocoa 导致 libEngine 断链, libGame 模块滞留旧版).
    return createSdl3Backend();
#endif
}

} // namespace infra::platform

// 后端工厂头(实际链接的后端; 未链接的后端调用将链接失败 —— 构建结构保证).
#if !defined(PICTOR_HEADLESS) && !defined(__APPLE__) && !(defined(_WIN32) && defined(PICTOR_BACKEND_WIN32))
#    include <infra/platform/backends/SDL3Backend.hpp>
#endif
#include <infra/platform/backends/NullBackend.hpp>
