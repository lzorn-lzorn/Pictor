# InfraFontCook — 字体烹饪模块(字形光栅化/图集/SDF).
# 依赖 platform 内配置的私有 freetype/harfbuzz 目标: 本目录在
# src/infra/CMakeLists.txt 中 platform 之后 add_subdirectory(目标全局可见,
# 其 PUBLIC include 目录随链接流入).
add_library(InfraFontCook STATIC
    FontAtlasData.cpp
    FontAtlasBuilder.cpp
)
target_include_directories(InfraFontCook PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_compile_features(InfraFontCook PUBLIC cxx_std_23)
target_link_libraries(InfraFontCook PUBLIC InfraAssetApi InfraCookTexture PRIVATE freetype harfbuzz)
if(MSVC)
    target_compile_options(InfraFontCook PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(InfraFontCook PRIVATE -Wall -Wextra)
endif()
