# InfraCookMesh — 网格烹饪模块(焊接/法线/切线/LOD 简化/凸包碰撞).
# 独立 STATIC 模块(不进 Infra 伞形目标); 实现文件在此追加.
add_library(InfraCookMesh STATIC
    CookedMeshData.cpp
    MeshCook.cpp
)
target_include_directories(InfraCookMesh PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraCookMesh PUBLIC cxx_std_23)
target_link_libraries(InfraCookMesh PUBLIC InfraAssetApi InfraMath)
if(MSVC)
    target_compile_options(InfraCookMesh PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(InfraCookMesh PRIVATE -Wall -Wextra)
endif()
