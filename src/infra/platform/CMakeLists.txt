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
# PlatformFont — font/ 子模块全部实现: 系统字体发现提供者(CoreText/Null)
# + 字体文本后端(FreeType + HarfBuzz: 解析/整形/光栅化/排版).
# 平台头不出公共头; freetype/harfbuzz 为 PRIVATE 依赖, 上层(caelum
# FontService / 引擎文字子系统)只面对 FontTextBackend 头. 独立于
# PlatformCore 的窗口/事件前端, caelum 可只链接本目标获得全部字体能力.
# ---------------------------------------------------------------------------
# harfbuzz 的 hb-ft 互操作: 其 CMake 检测到已存在的 freetype 目标即自动
# 开启(HB_HAVE_FREETYPE 由 TARGET freetype 推断), 因此 freetype 必须先配.
add_subdirectory(${CMAKE_SOURCE_DIR}/external/freetype "${CMAKE_BINARY_DIR}/external/freetype"
                 EXCLUDE_FROM_ALL)

set(HB_CMAKE_SHOW_NOTICE OFF CACHE BOOL "" FORCE)
set(HB_BUILD_SUBSET OFF CACHE BOOL "" FORCE)
set(HB_BUILD_RASTER OFF CACHE BOOL "" FORCE)
set(HB_BUILD_VECTOR OFF CACHE BOOL "" FORCE)
set(HB_BUILD_GPU OFF CACHE BOOL "" FORCE)
set(HB_HAVE_CORETEXT OFF CACHE BOOL "" FORCE)   # 仅需 'ot' 整形器, 免 CoreText 链接
add_subdirectory(${CMAKE_SOURCE_DIR}/external/harfbuzz "${CMAKE_BINARY_DIR}/external/harfbuzz"
                 EXCLUDE_FROM_ALL)

add_library(PlatformFont STATIC
    font/FontTextBackend.cpp
    font/SystemFontDiscovery.cpp
    font/NullFontProvider.cpp
)

# 系统字体提供者: 字体发现与窗口后端解耦, 按平台选择实现
#   Apple     — CoreText(纯 C API, 无窗口依赖, headless 可用)
#   Windows   — 注册表枚举(无 DirectWrite 依赖; %WINDIR%\Fonts 路径解析)
#   其余      — Null 占位(能力 false; fontconfig 提供者待补)
# A 方案 §3: 平台提供者实现收进 backends/<os>/font/.
if(APPLE)
    target_sources(PlatformFont PRIVATE backends/apple/font/CoreTextFontProvider.cpp)
    target_link_libraries(PlatformFont PUBLIC "-framework CoreText" "-framework CoreFoundation")
elseif(WIN32)
    target_sources(PlatformFont PRIVATE backends/win32/font/WindowsFontProvider.cpp)
endif()

target_include_directories(PlatformFont PUBLIC . ../..)
target_link_libraries(PlatformFont PUBLIC InfraCommon PRIVATE freetype harfbuzz)
target_compile_features(PlatformFont PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(PlatformFont PRIVATE /W4 /utf-8)
else()
    target_compile_options(PlatformFont PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# PlatformOs — 操作系统原语叶子目标: 时间 / 文件映射 / 命名事件 / 进程句柄 /
# 系统信息. 不链接 Infra / SDL / 字体 —— watchdog 独立进程与引擎共用同一
# 实现(文件相关的跨平台操作统一在此封装, 上层一律复用, 不私造平台分支).
# A 方案 §3: 跨 OS 实现全部收进 backends/<os>/os/(公共头留在原目录).
# ---------------------------------------------------------------------------
set(PLATFORM_OS_SRC
    backends/posix/os/TimeGeneric.cpp
    backends/win32/os/TimeWin32.cpp
    backends/apple/os/TimeApple.cpp
    backends/linux/os/TimeLinux.cpp
)

if(WIN32)
    list(APPEND PLATFORM_OS_SRC
        backends/win32/Win32Utils.cpp
        backends/win32/os/SharedFileMappingWin32.cpp
        backends/win32/os/NamedEventWin32.cpp
        backends/win32/os/ProcessHandleWin32.cpp
        backends/win32/os/SystemInfoWin32.cpp
    )
else()
    list(APPEND PLATFORM_OS_SRC
        backends/posix/os/SharedFileMappingPosix.cpp
        backends/posix/os/NamedEventPosix.cpp
        backends/posix/os/ProcessHandlePosix.cpp
        backends/posix/os/SystemInfoPosix.cpp
    )
endif()

add_library(PlatformOs STATIC ${PLATFORM_OS_SRC})
target_include_directories(PlatformOs PUBLIC . ../..)
# 钉死 C++20: 本目标代码只用 C++20(引擎全局标准为 C++23, cxx_std_20 只作下限
# 不会降低 —— 显式 CXX_STANDARD 保证 PlatformOs 长期保持 C++20 可编译).
set_target_properties(PlatformOs PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO)

if(MSVC)
    target_compile_options(PlatformOs PRIVATE /W4 /utf-8)
else()
    target_compile_options(PlatformOs PRIVATE -Wall -Wextra)
    find_package(Threads REQUIRED)
    target_link_libraries(PlatformOs PUBLIC Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# PlatformCore — 平台无关前端 + Null/Mock 后端(字体提供者与文本后端在
# PlatformFont, 经 PUBLIC 链接带入; 时间/文件/进程等 OS 原语在 PlatformOs,
# PUBLIC 链接向引擎侧透出)
# ---------------------------------------------------------------------------
add_library(PlatformCore STATIC
    GenericApplication.cpp
    PlatformEventBus.cpp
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
)

# PUBLIC 暴露 platform/ 与 src/(模块根)两级, 使模块内部与外部都能以
# <infra/platform/...> 前缀引用.
target_include_directories(PlatformCore PUBLIC . ../..)
target_link_libraries(PlatformCore PUBLIC Infra PlatformFont PlatformOs)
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
