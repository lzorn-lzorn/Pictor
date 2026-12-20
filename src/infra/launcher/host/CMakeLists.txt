# host — 宿主基础设施: 动态库加载封装 + 入口 main.
#
# InfraModuleLoader — ModuleLoader 封装(无状态, 宿主与引擎 DLL 均可链接);
# 入口 HostMain.cpp 由宿主可执行文件直接编译(入口源文件属于
# infra/launcher/host, CMake 4 起可执行目标必须显式列出源文件), 保证
# "入口在 infra"的定位.

add_library(InfraModuleLoader STATIC
    ModuleLoader.cpp
)

target_include_directories(InfraModuleLoader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_link_libraries(InfraModuleLoader PUBLIC Infra)
target_compile_features(InfraModuleLoader PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraModuleLoader PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraModuleLoader PRIVATE -Wall -Wextra)
endif()
