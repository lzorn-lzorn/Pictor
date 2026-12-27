# SkeletonTests — infra/asset/skeleton 模块契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: 各 IR 二进制序列化往返 / 剪辑采样 / 重定向 / 根运动提取 /
# 半精度量化往返与 QuantizedClip 序列化 / RDP 关键帧消减 / 最小 glTF 翻译 /
# 角色聚合资产 codec 往返。链接 InfraSkeleton 静态库与 Infra 伞形核心直接运行。
add_executable(SkeletonTests
    TestMain.cpp
    SkeletonTests.cpp
)
target_include_directories(SkeletonTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(SkeletonTests PRIVATE InfraSkeleton Infra)
target_compile_features(SkeletonTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(SkeletonTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(SkeletonTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(SkeletonTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME SkeletonTests COMMAND SkeletonTests)
