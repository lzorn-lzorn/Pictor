# watchdog — 跨进程游戏线程监控子系统(C++20).
#
# 两个目标:
#   * InfraWatchdogClient — 主进程侧客户端(建 IPC 文件 / 拉起 watchdog /
#     心跳 / 共享日志双写 / 检查点 / 运行期策略命令), 静态库接入 InfraDriver;
#   * PictorWatchdog — watchdog 独立进程(监控循环 / 共享日志让行写 / 回调 /
#     策略 / 崩溃快照).
# 跨平台文件映射 / 命名事件 / 进程 / 时间等原语复用 GenericPlatform 的
# PlatformOs 叶子目标 —— watchdog 进程不链接 Infra / SDL, 引擎崩溃后独立
# 存活收尾. 模块自身只用 C++20; 客户端亦可在引擎的 C++23 工具链下编译.

add_library(InfraWatchdogClient STATIC
    WatchdogClient.cpp
)
target_include_directories(InfraWatchdogClient PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_link_libraries(InfraWatchdogClient PUBLIC PlatformOs)
set_target_properties(InfraWatchdogClient PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO)

add_executable(PictorWatchdog
    WatchdogMain.cpp
    Watchdog.cpp
    WatchdogConfig.cpp
)
target_include_directories(PictorWatchdog PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_link_libraries(PictorWatchdog PRIVATE PlatformOs)
set_target_properties(PictorWatchdog PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

foreach(_target IN ITEMS InfraWatchdogClient PictorWatchdog)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${_target} PRIVATE -Wall -Wextra)
    endif()
endforeach()
