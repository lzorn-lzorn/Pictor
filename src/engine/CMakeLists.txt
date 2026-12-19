# Engine — 渲染 / 引擎外壳 + 初始化编排 + 子模块生命周期
#
# 模块内部结构:
#   renderer/     SDL3 窗口 + 事件轮询 + 渲染子系统(RendererSubsystem;
#                 SDL3 由 infra/platform 配置)
#   initializer/  初始化器(Initializer: 引导 + 子系统统一依赖图)与子系统接口
#   module/       子模块生命周期: ISubModule 接口 / ModuleManager 驱动器 /
#                 内置模块(RenderModule / UiModule / GameModule)
#
# platform/ 与 rhi/ 已移入 infra(src/infra/platform、src/infra/rhi), 由
# infra/CMakeLists.txt 添加; Engine 仍聚合 Renderer / Rhi / GenericPlatform
# 三个内部目标。
#
# 构建模式(本文件只做【整合】, 不直接链接任何外部库):
#   * 每个内部目标在自己目录的 CMakeLists 中链接自己需要的库, 各自链接各自的:
#       renderer/CMakeLists.txt → Infra(动态库) + Rhi + SDL3::SDL3
#       infra/rhi/CMakeLists.txt      → Infra(动态库) + Vulkan::Headers + GenericPlatform
#       infra/platform/CMakeLists.txt → SDL3::SDL3(含 SDL3 vendoring)
#     各模块对 Infra 的 PUBLIC 链接随下方整合传播给最终消费者;
#   * Engine 作为 engine 整体的静态库, 只在本文件合并内部模块目标, 不再
#     在此处链接 Infra 等库 —— Engine 自身对 Infra 的编译/链接要求经
#     Renderer / Rhi 的 PUBLIC 链接传递。
#   * UiModule 消费 caelum UI 框架(UiRoot), 故 Engine 直接链接 Caelum.

add_subdirectory(renderer)
add_subdirectory(ui)

add_library(Engine STATIC
    Engine.cpp
    initializer/Initializer.cpp
    module/ModuleManager.cpp
    module/RenderModule.cpp
    module/UiModule.cpp
    module/GameModule.cpp
    renderer/RendererSubsystem.cpp
)

target_include_directories(Engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# 整合内部模块目标(依赖已在各自 CMakeLists 中接好); Infra 动态库经
# Renderer / Rhi 的 PUBLIC 链接流入最终链接行。
# Game(游戏模块)由 GameModule 的 GameplaySubsystem 拉起; Caelum 提供
# UiModule 的 UiRoot; InfraLogger 提供 Initializer 使用的 LOG 系统.
target_link_libraries(Engine PUBLIC Renderer Rhi GenericPlatform InfraLogger Game Caelum EngineUi InfraImage)
target_compile_features(Engine PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(Engine PRIVATE /W4 /utf-8)
else()
    target_compile_options(Engine PRIVATE -Wall -Wextra)
endif()
