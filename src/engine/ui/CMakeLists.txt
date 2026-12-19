# EngineUi — caelum↔mirfak 渲染后端(IUIRenderer 实现).
#
# 文字子系统已收编进 caelum(FontService, 经 infra PlatformFont 的
# FontTextBackend); freetype/harfbuzz 在 infra/platform 内配置, 经
# Caelum 的 PUBLIC 依赖传递, 本目标不再直接触碰字体库.
add_library(EngineUi STATIC CaelumMirfakBackend.cpp)
target_include_directories(EngineUi PUBLIC . ..)
target_link_libraries(EngineUi PUBLIC Caelum Mirfak)
target_compile_features(EngineUi PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(EngineUi PRIVATE /W4 /utf-8)
else()
    target_compile_options(EngineUi PRIVATE -Wall -Wextra)
endif()
