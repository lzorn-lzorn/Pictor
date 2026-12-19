# MirfakScene — 场景组件 / 几何体 / 调试绘制 / GPU 网格注册表 / 资产 IR 桥接
add_library(MirfakScene STATIC
    Scene.cpp
    Primitives.cpp
    DebugDraw.cpp
    MeshRegistry.cpp
    RenderScene.cpp
    AssetBridge.cpp
)
add_library(mirfak::MirfakScene ALIAS MirfakScene)
target_include_directories(MirfakScene PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakScene PUBLIC cxx_std_23)
target_link_libraries(MirfakScene PUBLIC Infra MirfakCore)
if(MSVC)
    target_compile_options(MirfakScene PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakScene PRIVATE -Wall -Wextra)
endif()
