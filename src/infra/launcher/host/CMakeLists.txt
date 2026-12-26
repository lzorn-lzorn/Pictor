# host — 宿主基础设施: 动态库加载封装 + 宿主启动流程 + 入口注入.
#
# InfraModuleLoader — ModuleLoader 封装(无状态, 宿主与引擎 DLL 均可链接);
# InfraLauncher     — 宿主启动流程 RunPictorHost(无 main, 任意入口可复用;
#                      根/游戏模块真实文件名经编译定义注入);
# InfraMain         — 入口注入点: 真实 main 转发 PictorMain(SDLmain 同构),
#                      仅框架注入路径链接; PICTOR_CUSTOM_MAIN /
#                      PICTOR_MAIN_HANDLED 路径不链接它.
#
# 仓库自身宿主可执行文件的入口 TU(DefaultPictorMain.cpp, 提供 PictorMain)由根
# CMakeLists 直接编译进 Pictor 目标(CMake 4 起可执行目标必须显式列出源文件),
# 保证"入口在 infra"的定位; InfraMain 库供外部静态集成者链接.

add_library(InfraModuleLoader STATIC
    ModuleLoader.cpp
)

target_include_directories(InfraModuleLoader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_link_libraries(InfraModuleLoader PUBLIC Infra)
target_compile_features(InfraModuleLoader PUBLIC cxx_std_23)

# 宿主启动流程: 解析 --module → 加载根模块 → PictorRootEntry.
# 编译定义(模块文件名)沿用旧 HostMain 的注入方式, 由本目标承担.
add_library(InfraLauncher STATIC
    HostRunner.cpp
)

target_include_directories(InfraLauncher PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
# PlatformOs: getExecutableDirectory 等系统信息原语(模块路径解析用; 叶子目标,
# 不引入窗口/字体依赖, watchdog 与宿主共用同一实现).
target_link_libraries(InfraLauncher PUBLIC InfraModuleLoader PlatformOs)
target_compile_definitions(InfraLauncher PRIVATE
    PICTOR_WITH_ENGINE=$<BOOL:${PICTOR_WITH_ENGINE}>
    # 根/游戏模块的真实文件名由 CMake 注入(Windows: engine.dll/game.dll,
    # macOS: libEngine.dylib/libGame.so, Linux: libEngine.so/libGame.so),
    # 宿主与引擎不再硬编码 Windows 后缀.
    PICTOR_GAME_MODULE_NAME="$<TARGET_FILE_NAME:Game>")
if(PICTOR_WITH_ENGINE)
    target_compile_definitions(InfraLauncher PRIVATE
        PICTOR_ENGINE_MODULE_NAME="$<TARGET_FILE_NAME:Engine>")
endif()
target_compile_features(InfraLauncher PUBLIC cxx_std_23)

# 入口注入点: 真实 main → PictorMain(使用者 TU 的 main 经 PictorMain.hpp 改名).
add_library(InfraMain STATIC
    HostMain.cpp
)

target_include_directories(InfraMain PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_compile_features(InfraMain PUBLIC cxx_std_23)

foreach(_pictor_host_target IN ITEMS InfraModuleLoader InfraLauncher InfraMain)
    if(MSVC)
        target_compile_options(${_pictor_host_target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${_pictor_host_target} PRIVATE -Wall -Wextra)
    endif()
endforeach()
