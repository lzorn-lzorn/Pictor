# ReflectTests — infra/reflect 运行时反射契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: 身份/形状驻留/字段与访问器/Invoker/构造器/枚举/模块与自由函数/
# 重载组/默认参数/ValueBox 生命周期(含 move-only 与借用锚)/serde 形状驱动
# 往返(含基类链)/校验诊断/模块卸载。链接静态核心直接运行(headless)。
add_executable(ReflectTests
    TestMain.cpp
    ReflectTests.cpp
)
target_include_directories(ReflectTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(ReflectTests PRIVATE Infra)
target_compile_features(ReflectTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(ReflectTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(ReflectTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(ReflectTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME ReflectTests COMMAND ReflectTests)
