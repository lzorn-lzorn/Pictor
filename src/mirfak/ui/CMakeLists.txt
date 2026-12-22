# MirfakUI — UI 绘制协议 / 立即模式 / UI 渲染器
add_library(MirfakUI STATIC
    UI.cpp
    Immediate.cpp
    UIRenderer.cpp
    RuFrame.cpp
)
add_library(mirfak::MirfakUI ALIAS MirfakUI)
target_include_directories(MirfakUI PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakUI PUBLIC cxx_std_23)
target_link_libraries(MirfakUI PUBLIC Infra Rhi MirfakCore MirfakShaders)
if(MSVC)
    target_compile_options(MirfakUI PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakUI PRIVATE -Wall -Wextra)
endif()
