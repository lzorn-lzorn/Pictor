# platform — GenericApplication 平台抽象(前端/后端分离).
#
# 构建拆分体现"平台无关"的编译期保证:
#   * PlatformCore   — 平台无关前端(句柄表/事件队列/显示器对账/五子模块)
#                       + Null / Mock 后端; 不链接 SDL, 可在 headless CI
#                       单独构建测试;
#   * PlatformSDL3   — SDL3 底座后端(仅此目标链接 SDL3, SDL 头不进入公共头);
#   * GenericPlatform — 兼容聚合目标(INTERFACE): 引擎侧沿用旧目标名, 实际
#                       聚合 PlatformSDL3(其 PUBLIC 依赖带出 PlatformCore).
#
# 未来 Windows / macOS 原生后端(Win32Backend / CocoaBackend)落地时, 以
# PlatformWin32 / PlatformCocoa 并列加入, 应用在 AppInitDescriptor::Backend
# 注入不同实例即可切换 —— 引擎代码零改动.
#
# SDL3 (vendored under external/SDL) 在本文件内部完成配置: SDL3::SDL3 目标
# 必须先于 target_link_libraries 存在; 引擎侧 renderer/ 同样使用 SDL3,
# 直接复用这里创建的 SDL3::SDL3 目标(CMake 目标全局可见, 无需重复配置).
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/SDL "${CMAKE_BINARY_DIR}/external/SDL"
                 EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# PlatformCore — 平台无关前端 + Null/Mock 后端 + 字体提供者
# ---------------------------------------------------------------------------
add_library(PlatformCore STATIC
    GenericApplication.cpp
    impl/ApplicationImpl.cpp
    impl/EventQueue.cpp
    impl/EventSourceImpl.cpp
    impl/FontManagerImpl.cpp
    impl/MonitorManagerImpl.cpp
    impl/ServicesImpl.cpp
    impl/SurfaceManagerImpl.cpp
    impl/WindowManagerImpl.cpp
    backends/MockBackend.cpp
    backends/NullBackend.cpp
    font/NullFontProvider.cpp
    time/TimeGeneric.cpp
    time/TimeWin32.cpp
    time/TimeApple.cpp
    time/TimeLinux.cpp
)

# 系统字体提供者: 字体发现与窗口后端解耦, 按平台选择实现
#   Apple   — CoreText(纯 C API, 无窗口依赖, headless 可用)
#   其余    — Null 占位(能力 false; DirectWrite/fontconfig 提供者待补)
if(APPLE)
    target_sources(PlatformCore PRIVATE font/CoreTextFontProvider.cpp)
    target_link_libraries(PlatformCore PUBLIC "-framework CoreText" "-framework CoreFoundation")
endif()

# PUBLIC 暴露 platform/ 与 src/(模块根)两级, 使模块内部与外部都能以
# <infra/platform/...> 前缀引用.
target_include_directories(PlatformCore PUBLIC . ../..)
target_link_libraries(PlatformCore PUBLIC Infra)
target_compile_features(PlatformCore PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(PlatformCore PRIVATE /W4 /utf-8)
else()
    target_compile_options(PlatformCore PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# PlatformSDL3 — SDL3 底座后端(SDL 头只出现在 backends/SDL3Backend.cpp)
# ---------------------------------------------------------------------------
add_library(PlatformSDL3 STATIC
    backends/SDL3Backend.cpp
)

target_include_directories(PlatformSDL3 PUBLIC . ../..)
target_link_libraries(PlatformSDL3 PUBLIC PlatformCore SDL3::SDL3)
target_compile_features(PlatformSDL3 PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(PlatformSDL3 PRIVATE /W4 /utf-8)
else()
    target_compile_options(PlatformSDL3 PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# GenericPlatform — 兼容聚合目标(引擎 / RHI 沿用旧目标名)
# ---------------------------------------------------------------------------
add_library(GenericPlatform INTERFACE)
target_link_libraries(GenericPlatform INTERFACE PlatformSDL3)
