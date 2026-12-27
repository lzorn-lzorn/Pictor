# InfraTexture — 纹理资产模块(源图 + 容器):
#   * 源图解码(png/jpg/bmp 经 stb_image, webp 经 libwebp, svg 经 lunasvg
#     → RGBA8; 全部为 PRIVATE 依赖, 平台头不出公共头);
#   * 容器纹理(KTX1/KTX2/DDS): 头校验/元数据/透传/basis 转码,
#     依赖 vendored KTX-Software(全源码构建, ktx 为 PRIVATE 依赖).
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
# Pictor patch: 引擎消费"解释侧"(解析/校验/basis 转码)+"编码侧"
# (basis 编码器, 供 GPU 压缩步骤: RGBA8 → ETC1S/UASTC KTX2)。
# ASTC 编码器仍裁剪(入口在 astc_codec.cpp, 运行时按需转码已足够)。
set(KTX_FEATURE_ASTC OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_BASISU_ENCODE ON CACHE BOOL "" FORCE)

# 裁剪补丁在 configure 期应用(submodule 工作树不改; 重新拉取后自动生效):
# 新增 basisu_transcoder 目标与上述两个开关, 锚点不匹配时显式失败.
include(${CMAKE_SOURCE_DIR}/cmake/ApplyKtxPatches.cmake)
apply_ktx_patches(${CMAKE_SOURCE_DIR}/external/KTX-Software)

# 消除跨库同名选项污染: csv-parser(其它模块)注册的全局 BUILD_PYTHON 缓存变量
# 会被 basisu 误认为其 legacy 选项并告警 —— 在 KTX 配置前清掉该缓存项.
unset(BUILD_PYTHON CACHE)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/KTX-Software
                 ${CMAKE_BINARY_DIR}/external/KTX-Software
                 EXCLUDE_FROM_ALL)

# ---- libm 消解: 若干 vendored 上游(webp 等)会在部分平台上向链接行注入
# 字面量 m(Unix libm); MSVC 无 m.lib → LNK1104。CMake 解析链接名时优先
# 匹配目标: 注册同名空 INTERFACE 目标即可让全部 m 引用零开销落空。
# (经 CMake file-api 定位: 该残留来自 external/libwebp 的 webp 目标
#  链接命令; 上游变量在 Windows 分支为空但链接行仍带出该令牌)
if(WIN32)
    add_library(m INTERFACE)
    # m 被 libwebp 的链接接口引用(上游在部分分支注入 libm), 空壳目标须
    # 一并进入 WebPTargets 导出集, 否则 libwebp 的 install(EXPORT) 校验失败
    install(TARGETS m EXPORT WebPTargets)
endif()

# ---- libwebp: 只构建解码核心库, 全部工具/测试关闭 ----
set(WEBP_BUILD_ANIM_UTILS OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_CWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_DWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_GIF2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_IMG2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_VWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPINFO OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_LIBWEBPMUX OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPMUX OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/libwebp
                 ${CMAKE_BINARY_DIR}/external/libwebp
                 EXCLUDE_FROM_ALL)

# ---- lunasvg: SVG 光栅化(图标来源) ----
set(LUNASVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/lunasvg
                 ${CMAKE_BINARY_DIR}/external/lunasvg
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
target_link_libraries(InfraTexture PUBLIC InfraAssetApi PRIVATE ktx webp lunasvg)
target_compile_features(InfraTexture PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraTexture PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraTexture PRIVATE -Wall -Wextra)
endif()
