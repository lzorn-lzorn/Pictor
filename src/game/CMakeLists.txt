# Game — 游戏模块(与 infra / engine 平级)
#
# TODO: 引擎初始化完成后由 Engine 拉起 Game(尚未实现), 当前仅建立
#       构建层级, 不接入任何依赖.
add_library(Game STATIC
    MyGame.cpp
)

# 暴露 src/ 作为 include 根, 使 <engine/...> / <infra/...> / <game/...> 前缀可用.
target_include_directories(Game PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(Game PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(Game PRIVATE /W4 /utf-8)
else()
    target_compile_options(Game PRIVATE -Wall -Wextra)
endif()
