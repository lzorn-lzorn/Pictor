# MirfakScene — 场景组件 / 几何体 / 调试绘制 / GPU 网格注册表 / 资产 IR 桥接
# W2/W3: SceneCommand 命令流 / BVH / CPU 剔除 / MeshRenderProxy 游戏线程代理。
add_library(MirfakScene STATIC
    Scene.cpp
    Primitives.cpp
    DebugDraw.cpp
    MeshRegistry.cpp
    RenderScene.cpp
    AssetBridge.cpp
    ImportedScene.cpp
    Bvh.cpp
    Culling.cpp
    MeshRenderProxy.cpp
)
add_library(mirfak::MirfakScene ALIAS MirfakScene)
target_include_directories(MirfakScene PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakScene PUBLIC cxx_std_23)
# SceneCommand.hpp 引用 material::MaterialInstanceHandle(报告 §4.1 的 MaterialHandle 别名);
# ImportedScene.cpp 装配贴图经 infra::texture(RGBA8 解码)。
target_link_libraries(MirfakScene PUBLIC Infra InfraTexture MirfakCore MirfakMaterial)
if(MSVC)
    target_compile_options(MirfakScene PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakScene PRIVATE -Wall -Wextra)
endif()
