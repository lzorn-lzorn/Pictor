# PkgTests — infra/asset/pkg 运行时包模块契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: 3 资产打包往返(PAS2 逐字节一致 + unpack 内容身份 + fastKey 查找 +
# 确定性重建) / 100 条索引二分查找 / 构建器错误路径(空输入 / 同哈希不同内容 /
# 条目上限 / 非法信封) / 腐坏输入拒绝(截断 / 魔数 / 条目偏移 / 排序, 无崩溃) /
# PakProvider 端到端(AssetManager::loadSync → 负载相等 + as<MeshData> 解码往返 +
# 权威性裁决 + 未命中 NotFound)。链接 InfraPkg + Infra 静态核心直接运行。
add_executable(PkgTests
    TestMain.cpp
    PkgTests.cpp
)
target_include_directories(PkgTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(PkgTests PRIVATE InfraPkg Infra)
target_compile_features(PkgTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(PkgTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(PkgTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(PkgTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME PkgTests COMMAND PkgTests)
