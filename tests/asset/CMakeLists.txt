# AssetTests — infra/asset 导入管线契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: PAS1 封装往返与拒收路径 / MeshData·SceneData 序列化 / OBJ 翻译 /
# 管线步骤 / ImportService 端到端与缓存 / 数据库 / 图像与 UI 集成 /
# mirfak 桥接。链接静态核心直接运行(headless, 无 Vulkan 运行期依赖)。
add_executable(AssetTests
    TestMain.cpp
    AssetEnvelopeTests.cpp
    AssetManagerTests.cpp
    AsyncLoadTests.cpp
    TypedSettingsTests.cpp
    MeshDataTests.cpp
    ObjTranslatorTests.cpp
    MtlTranslatorTests.cpp
    PipelineTests.cpp
    ImportServiceTests.cpp
    AssetDatabaseTests.cpp
    ImageAssetTests.cpp
    UIAssetTests.cpp
    AssetBridgeTests.cpp
    TextureContainerTests.cpp
    CachePruneTests.cpp
    UIDependencyTests.cpp
)
target_include_directories(AssetTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(AssetTests PRIVATE Infra InfraTexture Caelum MirfakScene ktx)
target_compile_features(AssetTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(AssetTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(AssetTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(AssetTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME AssetTests COMMAND AssetTests)
