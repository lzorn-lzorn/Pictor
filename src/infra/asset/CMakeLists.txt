# InfraAsset — 资产模块: 全引擎通用资源定位器(Url)与统一资产容器
# (Asset/PAS1 二进制封装/解码器注册表/字体封装/资产管理器) + 导入管线
# (翻译层/策略层/缓存/数据库/编排服务). OBJECT 库: 目标文件由伞形目标
# Infra 聚合.
add_library(InfraAsset OBJECT
    Url.cpp
    Asset.cpp
    AssetCodec.cpp
    FontFile.cpp
    AssetManager.cpp
    # —— 导入管线核心 ——
    ImportSettings.cpp
    AssetCache.cpp
    AssetDatabase.cpp
    ImportService.cpp
    # —— 中间表示(可二进制序列化, 引擎可自导入) ——
    mesh/MeshData.cpp
    scene/SceneData.cpp
    # —— 格式翻译层 ——
    translators/ITranslator.cpp
    translators/PasTranslator.cpp
    translators/ObjTranslator.cpp
    # —— 策略层 ——
    pipeline/Pipeline.cpp
    pipeline/ValidateMeshStep.cpp
)

# 暴露 src/ 作为 include 根, 使 <infra/asset/...> 前缀可用.
target_include_directories(InfraAsset PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraAsset PUBLIC cxx_std_23)

# 依赖: Url/负载哈希复用 infra/math(Hash.hpp, header-only);
# GId/Handle/HandlePool 在 InfraFunctions; Any 在 InfraContainers;
# AssetDatabase 的 JSON 持久化经 InfraSerde.
target_link_libraries(InfraAsset PUBLIC
    InfraCommon InfraMath InfraContainers InfraFunctions InfraSerde)

# InfraAssetApi — 资产模块的"头文件接口"(INTERFACE, 不携带对象文件).
# OBJECT 库一旦被其它静态库链接, 其对象文件会嵌入该静态库 —— 引擎对
# InfraImage/Caelum 做 WHOLE_ARCHIVE 整库并入时会与 Infra 伞形库内的同一批
# 对象重复定义(LNK2005)。业务模块只经本目标 PUBLIC 传播资产 API,
# 对象文件仍仅由伞形目标 Infra 聚合一次。
add_library(InfraAssetApi INTERFACE)
target_include_directories(InfraAssetApi INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraAssetApi INTERFACE cxx_std_23)
target_link_libraries(InfraAssetApi INTERFACE
    InfraCommon InfraMath InfraContainers InfraFunctions InfraSerde)

if(MSVC)
    target_compile_options(InfraAsset PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraAsset PRIVATE -Wall -Wextra)
endif()
