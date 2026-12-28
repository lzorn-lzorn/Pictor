# InfraAsset — 资产模块: 统一资产容器
# (Asset/PAS2 二进制封装/解码器注册表/字体封装/资产管理器) + 导入管线
# (翻译层/策略层/缓存/数据库/编排服务). OBJECT 库: 目标文件由伞形目标
# Infra 聚合.
add_library(InfraAsset OBJECT
    Asset.cpp
    AssetCodec.cpp
    AssetManager.cpp
    # —— 内容身份(BLAKE3-256) ——
    hash/ContentId.cpp
    # —— 字体封装 ——
    font/FontFile.cpp
    # —— 导入管线核心 ——
    ImportSettings.cpp
    AssetCache.cpp
    AssetDatabase.cpp
    ImportService.cpp
    # —— 中间表示(可二进制序列化, 引擎可自导入) ——
    mesh/MeshData.cpp
    scene/SceneData.cpp
    material/MtlData.cpp
    # —— 格式翻译层 ——
    translators/ITranslator.cpp
    translators/PasTranslator.cpp
    translators/ObjTranslator.cpp
    translators/MtlTranslator.cpp
    # —— 策略层 ——
    pipeline/Pipeline.cpp
    pipeline/ValidateMeshStep.cpp
)

# BLAKE3 — 内容身份哈希的 C 实现(官方上游, 公开领域). Blake3 静态库经
# Infra 伞形目标 PRIVATE 链接(对象文件的符号解析发生在最终归档);
# 本处 add_subdirectory 只保证目标在聚合前存在. 上游子模块根目录不含
# CMakeLists.txt, C 实现的构建入口在 c/ 子目录(目标 blake3, 别名
# BLAKE3::blake3), 与官方 x86/NEON/汇编分派配置一致.
#
# 兼容性兜底: 上游在 project() 中无条件启用纯 ASM 语言; CMake >= 4.0 起
# MSVC 不再被视作汇编器(策略 CMP0194), Windows-MSVC 平台模块不生成纯 ASM
# 编译规则, Ninja 生成阶段会报 "CMAKE_ASM_COMPILE_OBJECT not set"。MSVC 下
# BLAKE3 的汇编源(.asm)走 ASM_MASM, 本工程没有任何 .s/.S 源, 故补一个占位
# 规则以满足生成阶段的变量检查(该规则不会被实际触发); 重新检出官方子模块
# (覆盖上面的本地补丁)后也不会复发。
if(MSVC AND CMAKE_VERSION VERSION_GREATER_EQUAL "4.0")
    set(CMAKE_ASM_COMPILE_OBJECT "<CMAKE_ASM_COMPILER> <FLAGS> <SOURCE>")
endif()

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../external/BLAKE3/c
                 ${CMAKE_CURRENT_BINARY_DIR}/blake3
                 EXCLUDE_FROM_ALL)

# 暴露 src/ 作为 include 根, 使 <infra/asset/...> 前缀可用.
target_include_directories(InfraAsset PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
# blake3.h 仅 ContentId.cpp 编译需要(PRIVATE, 不出公共头)
target_include_directories(InfraAsset PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../external/BLAKE3/c)
target_compile_features(InfraAsset PUBLIC cxx_std_23)

# 依赖: Url 在 InfraCommon(对象经伞形 Infra 聚合), 负载哈希复用
# infra/math(Hash.hpp, header-only); GId/Handle/HandlePool 在 InfraFunctions;
# Any 在 InfraContainers; AssetDatabase 的 JSON 持久化经 InfraSerde.
target_link_libraries(InfraAsset PUBLIC
    InfraCommon InfraMath InfraContainers InfraFunctions InfraSerde)

# InfraAssetApi — 资产模块的"头文件接口"(INTERFACE, 不携带对象文件).
# OBJECT 库一旦被其它静态库链接, 其对象文件会嵌入该静态库 —— 引擎对
# InfraTexture/Caelum 做 WHOLE_ARCHIVE 整库并入时会与 Infra 伞形库内的同一批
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

# —— 具体资产类型的导入实现(后置于 InfraAssetApi: 均经其头文件接口单向
#    依赖资产模块, 资产模块不感知具体类型) ——
#   * texture — 纹理资产(源图 stb 解码 + KTX1/KTX2/DDS 容器, 单一目标).
add_subdirectory(texture)
#   * 可选独立模块(不进 Infra 伞形目标, 消费者按需链接):
#     datatable / cooktexture / cookmesh / skeleton / pkg / audiocook.
add_subdirectory(datatable)
add_subdirectory(cooktexture)
add_subdirectory(cookmesh)
add_subdirectory(skeleton)
add_subdirectory(pkg)
add_subdirectory(audiocook)
