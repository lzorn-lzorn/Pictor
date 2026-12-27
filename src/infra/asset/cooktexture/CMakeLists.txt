# InfraCookTexture — 纹理烹饪模块(尺寸规范化/mip 链/颜色空间/图集打包).
# 独立 STATIC 模块(不进 Infra 伞形目标); 实现文件在此追加.
add_library(InfraCookTexture STATIC
    ImageCook.cpp
    AtlasPacker.cpp
    BasisCompressor.cpp
)
target_include_directories(InfraCookTexture PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraCookTexture PUBLIC cxx_std_23)
target_link_libraries(InfraCookTexture PUBLIC InfraAssetApi PRIVATE ktx)
if(MSVC)
    target_compile_options(InfraCookTexture PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(InfraCookTexture PRIVATE -Wall -Wextra)
endif()
