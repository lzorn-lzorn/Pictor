# Game — 游戏模块(与 infra / engine 平级)
#
# Game 由引擎初始化末段拉起(Initializer 的 GameplaySubsystem, Stage::Gameplay,
# 硬依赖 renderer —— RHI 系统与 RhiThread 先于 Game 就绪); 三角形渲染资源与
# 逐帧录制都在 Game 内, 引擎主循环经 Game::tick 驱动.
add_library(Game STATIC
    Game.cpp
)

# 暴露 src/ 作为 include 根, 使 <engine/...> / <infra/...> / <game/...> 前缀可用.
target_include_directories(Game PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(Game PUBLIC cxx_std_23)

# 各自链接各自的: Rhi 经 PUBLIC 传播 <infra/rhi/...> 与内嵌 SPIR-V 头
# (<triangle_*_spv.h>) 以及 Infra; 渲染走 mirfak(RDG/材质/场景/UI);
# 日志宏使用 InfraLogger.
target_link_libraries(Game PUBLIC Rhi InfraLogger Mirfak InfraImage)

if(MSVC)
    target_compile_options(Game PRIVATE /W4 /utf-8)
else()
    target_compile_options(Game PRIVATE -Wall -Wextra)
endif()
