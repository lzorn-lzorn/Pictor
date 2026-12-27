# InfraSkeleton — 骨骼动画模块(骨架/蒙皮网格/动画剪辑 IR + 二进制序列化
# + 重定向/根运动/量化与消减工具 + glTF 角色翻译 + 角色聚合资产 codec).
# 独立 STATIC 模块(不进 Infra 伞形目标, 消费者按需链接).
add_library(InfraSkeleton STATIC
    SkeletonData.cpp
    SkinnedMeshData.cpp
    AnimationClipData.cpp
    CharacterAsset.cpp
    AnimationTools.cpp
    GltfTranslator.cpp
    # —— 外部依赖: tinygltf v3(C API; 上游主线的构建方式 = .c 单翻译单元) ——
    ../../../../external/tinygltf/tiny_gltf_v3.c
)
# tiny_gltf_v3.c 按 C11 编译(上游 CMake 同配置), 其余源为 C++23.
set_source_files_properties(
    ../../../../external/tinygltf/tiny_gltf_v3.c
    PROPERTIES LANGUAGE C)
set_target_properties(InfraSkeleton PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(InfraSkeleton PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_include_directories(InfraSkeleton PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../external/tinygltf)
target_compile_features(InfraSkeleton PUBLIC cxx_std_23)
target_link_libraries(InfraSkeleton PUBLIC InfraAssetApi InfraMath)
if(MSVC)
    # /Zc:preprocessor 仅适用于 C++; C 源只加 /W4 /utf-8.
    target_compile_options(InfraSkeleton PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/Zc:preprocessor>
        $<$<COMPILE_LANGUAGE:C>:/W4;/utf-8>)
else()
    target_compile_options(InfraSkeleton PRIVATE -Wall -Wextra)
endif()
