# SerdeTests — infra/serde 二进制后端契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: SerdeBinaryEngine 标量/容器/tagged/datetime 往返与确定性 / 截断与
# 尾部字节拒绝 / 未知标签 / 嵌套深度上限 / 反射 binary_block 整块往返 /
# 类型哈希与 schema 版本校验 / 整数窄化范围检查。链接静态核心直接运行。
add_executable(SerdeTests
    TestMain.cpp
    SerdeBinaryTests.cpp
)
target_include_directories(SerdeTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(SerdeTests PRIVATE Infra)
target_compile_features(SerdeTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(SerdeTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(SerdeTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(SerdeTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME SerdeTests COMMAND SerdeTests)
