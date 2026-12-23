# MirfakTests — W2/W3/W5 场景增量提交/剔除/材质打包单测(EXCLUDE_FROM_ALL,
# 不进入默认构建; 仅在 PICTOR_BUILD_TESTS=ON 下由 src/mirfak/CMakeLists.txt
# add_subdirectory 引入).
#
# 六个套件(单可执行, testkit 自包含骨架):
#   SceneCommandTests     — 命令流/槽位表/世代/代理入队语义;
#   BvhTests              — BVH 保守性与 10k 随机盒 vs 暴力剔除;
#   CullingTests          — 视锥剔除集合/排序/光源分流/并行位一致性;
#   MaterialPackingTests  — W5 std140 打包布局(C4 清单偏移) + 待定参数通道(方案 A);
#   UiMergeTests          — RuFrame::MergeToDrawList/fillBatchIds(元素/直通/UB 修复);
#   ImageSinkTests        — PPM/TGA 字节级写出(H7 失败可检测/TGA 头)。
# 纯 CPU, 无 GPU/Vulkan 运行期依赖(链接静态库即可运行).
add_executable(MirfakTests EXCLUDE_FROM_ALL
    TestMain.cpp
    SceneCommandTests.cpp
    BvhTests.cpp
    CullingTests.cpp
    MaterialPackingTests.cpp
    UiMergeTests.cpp
    ImageSinkTests.cpp
)
target_include_directories(MirfakTests PRIVATE ${CMAKE_SOURCE_DIR}/src)
# MirfakUI: RuFrame 合并(仅 UI 数据结构); MirfakOffline: ImageSink 写出
# (仅引用其 ImageSink.cpp 对象, 静态库未引用的 render 对象不会被链接)。
target_link_libraries(MirfakTests PRIVATE MirfakScene MirfakMaterial MirfakUI MirfakOffline)
target_compile_features(MirfakTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(MirfakTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    # /EHsc: 测试骨架以异常报告失败用例, 需要 C++ 展开语义.
    target_compile_options(MirfakTests PRIVATE /W4 /utf-8 /EHsc)
else()
    target_compile_options(MirfakTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME MirfakTests COMMAND MirfakTests)
set_tests_properties(MirfakTests PROPERTIES TIMEOUT 120)
