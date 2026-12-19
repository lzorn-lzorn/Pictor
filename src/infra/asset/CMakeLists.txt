# InfraAsset — 资产模块: 全引擎通用资源定位器(Url)与统一资产容器
# (Asset/PAS1 二进制封装/解码器注册表/字体封装/资产管理器). OBJECT 库:
# 目标文件由伞形目标 Infra 聚合.
add_library(InfraAsset OBJECT
    Url.cpp
    Asset.cpp
    AssetCodec.cpp
    FontFile.cpp
    AssetManager.cpp
)

# 暴露 src/ 作为 include 根, 使 <infra/asset/...> 前缀可用.
target_include_directories(InfraAsset PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraAsset PUBLIC cxx_std_23)

# 依赖: Url/负载哈希复用 infra/math(Hash.hpp, header-only);
# GId/Handle/HandlePool 在 InfraFunctions; Any 在 InfraContainers.
target_link_libraries(InfraAsset PUBLIC InfraCommon InfraMath InfraContainers InfraFunctions)

if(MSVC)
    target_compile_options(InfraAsset PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraAsset PRIVATE -Wall -Wextra)
endif()
