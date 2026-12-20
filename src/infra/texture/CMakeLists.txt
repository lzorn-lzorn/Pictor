# InfraTexture — 容器纹理(KTX1/KTX2/DDS)导入: 头校验/元数据/透传/basis 转码.
#
# 依赖 KTX-Software(vendored under external/KTX-Software, 全源码构建;
# basis_universal/astc-encoder/dfdutils 等全部内嵌依赖随仓库提供)。
# ktx 为 PRIVATE 依赖: 平台头(ktx.h)不出公共头(与 PlatformFont 的
# freetype/harfbuzz 同模式)。选项全部收紧: 不构建 KTX 测试/工具/文档/绑定,
# 不引入 Vulkan/GL 上传路径(引擎渲染端自行上传)。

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
add_subdirectory(${CMAKE_SOURCE_DIR}/external/KTX-Software
                 ${CMAKE_BINARY_DIR}/external/KTX-Software
                 EXCLUDE_FROM_ALL)

add_library(InfraTexture STATIC
    ContainerTexture.cpp
    AssetBinding.cpp
)
add_library(infra::InfraTexture ALIAS InfraTexture)
target_include_directories(InfraTexture PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(InfraTexture PUBLIC InfraAssetApi PRIVATE ktx)
target_compile_features(InfraTexture PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraTexture PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraTexture PRIVATE -Wall -Wextra)
endif()
