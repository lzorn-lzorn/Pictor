# driver — InfraDriver: 引擎无关的底层启动框架(所有游戏共用的最薄公共底座).
#
# 启动顺序: 内存分配器 → 日志 → 任务线程池 → 平台窗口/事件 → RHI 渲染器;
# 关闭逆序(幂等). 不依赖 engine/mirfak/caelum —— 渲染框架与 UI 由根模块
# (引擎或游戏)在 boot 之后自行拉起.

add_library(InfraDriver STATIC
    InfraDriver.cpp
)

target_include_directories(InfraDriver PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_link_libraries(InfraDriver PUBLIC Infra GenericPlatform Rhi InfraWatchdogClient)
target_compile_features(InfraDriver PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraDriver PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraDriver PRIVATE -Wall -Wextra)
endif()
