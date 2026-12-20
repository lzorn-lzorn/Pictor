# InfraTexture — 纹理资产模块(源图 + 容器):
#   * 源图解码(png/jpg/webp/avif… → RGBA8, vendored stb_image 单头库);
#   * 容器纹理(KTX1/KTX2/DDS): 头校验/元数据/透传/basis 转码,
#     依赖 vendored KTX-Software(全源码构建, ktx 为 PRIVATE 依赖:
#     平台头 ktx.h 不出公共头, 与 PlatformFont 的 freetype 同模式)。
#   单一目标单一命名空间(infra::texture): 2026-12-20 由 image/texture
#   两目录合并而来(Image 类别并入 Texture 后目录随之一致)。

# 静态构建: 对象并入 InfraTexture → Engine.dll(引擎既定架构).
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_TESTS OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_TOOLS OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_TOOLS_CTS OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_DOC OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_JNI OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_PY OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_JS OFF CACHE BOOL "" FORCE)
set(KTX_WERROR OFF CACHE BOOL "" FORCE)
set(KTX_EMBED_BITCODE OFF CACHE BOOL "" FORCE)
set(LIBKTX_FEATURE_VK_UPLOAD OFF CACHE BOOL "" FORCE)
set(LIBKTX_FEATURE_GL_UPLOAD OFF CACHE BOOL "" FORCE)
set(LIBKTX_FEATURE_ETC_UNPACK OFF CACHE BOOL "" FORCE)
# Pictor patch: 引擎只消费"解释侧"(解析/校验/basis 转码) ——
# 编码器(basis 编码 + ASTC 编码)整体裁剪: 不构建 basisu_encoder/astc-encoder,
# libktx 只链接 basisu_transcoder(转码实现 + zstd).
set(KTX_FEATURE_ASTC OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_BASISU_ENCODE OFF CACHE BOOL "" FORCE)

# 裁剪补丁在 configure 期应用(submodule 工作树不改; 重新拉取后自动生效):
# 新增 basisu_transcoder 目标与上述两个开关, 锚点不匹配时显式失败.
include(${CMAKE_SOURCE_DIR}/cmake/ApplyKtxPatches.cmake)
apply_ktx_patches(${CMAKE_SOURCE_DIR}/external/KTX-Software)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/KTX-Software
                 ${CMAKE_BINARY_DIR}/external/KTX-Software
                 EXCLUDE_FROM_ALL)

add_library(InfraTexture STATIC
    ImageFile.cpp
    ContainerTexture.cpp
    AssetBinding.cpp
)
add_library(infra::InfraTexture ALIAS InfraTexture)
# 公共头两级: src( <infra/...> 前缀) + external(stb 单头库, ImageFile.cpp 私有使用).
target_include_directories(InfraTexture PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../../..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../../external)
target_link_libraries(InfraTexture PUBLIC InfraAssetApi PRIVATE ktx)
target_compile_features(InfraTexture PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraTexture PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraTexture PRIVATE -Wall -Wextra)
endif()
