# Game — 游戏模块(动态库), 按编译选项二选一形态:
#
#   PICTOR_WITH_ENGINE=ON (默认): 引擎拉游戏 —— 实现 ISubModule
#     (module/GameModule.*; GameModuleEntry.cpp 导出 C 链接工厂), 链接
#     Engine 导入库, 经注册表消费渲染/UI 服务; 基础模块由 Engine.dll
#     内嵌(单所有者), 游戏不重复链接;
#
#   PICTOR_WITH_ENGINE=OFF: 宿主直接拉游戏 —— shell/RootEntry.cpp 导出
#     PictorRootEntry, 内嵌基础模块(Infra/Mirfak/Caelum)自驱动主循环.

add_library(Game MODULE
    Game.cpp
)

target_include_directories(Game PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# PICTOR_WITH_ENGINE 以预处理器宏注入本目标: Game.cpp 中引擎专属接线
# (UISubsystem 的窗口 schema 应用)仅在引擎路径编译 —— 路径 B 不构建引擎,
# 引用 engine 侧符号会导致 libGame.so 链接失败.
target_compile_definitions(Game PRIVATE
    PICTOR_WITH_ENGINE=$<BOOL:${PICTOR_WITH_ENGINE}>)

if(PICTOR_WITH_ENGINE)
    target_sources(Game PRIVATE
        module/GameModule.cpp
        module/GameModuleEntry.cpp
    )
    # 路径 A: 消费方只链接 Engine 导入库; 核心 API 以导入模式声明(dllimport),
    # 符号由 Engine.dll 导出(PICTOR_CORE_EXPORT 全局定义在此被 IMPORT 覆盖).
    target_compile_definitions(Game PRIVATE PICTOR_CORE_IMPORT)
    target_link_libraries(Game PUBLIC Engine EngineUsage)
else()
    target_sources(Game PRIVATE
        shell/RootEntry.cpp
    )
    target_link_libraries(Game PUBLIC
        Infra InfraDriver InfraModuleLoader InfraLogger Mirfak Caelum InfraTexture)
endif()

target_compile_features(Game PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(Game PRIVATE /W4 /utf-8)
else()
    target_compile_options(Game PRIVATE -Wall -Wextra)
endif()
