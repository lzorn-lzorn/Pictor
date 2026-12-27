# InfraPkg — 运行时包模块(.pkg 构建器/读取器 + PakProvider).
# 独立 STATIC 模块(不进 Infra 伞形目标); 实现文件在此追加.
add_library(InfraPkg STATIC
    PkgBuilder.cpp
    PkgReader.cpp
    PakProvider.cpp
)
target_include_directories(InfraPkg PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraPkg PUBLIC cxx_std_23)
target_link_libraries(InfraPkg PUBLIC InfraAssetApi)
if(MSVC)
    target_compile_options(InfraPkg PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(InfraPkg PRIVATE -Wall -Wextra)
endif()
