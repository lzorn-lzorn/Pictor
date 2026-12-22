# CaelumTests — 多窗口管理 / 焦点 / 路由框架测试(补充方案 §1-§4).
#
# 链接静态核心直接运行(headless, 无渲染/平台依赖); 测试经自包含断言
# 骨架(TestHarness.hpp), 与 tests/asset 同风格。

add_executable(CaelumTests
    TestMain.cpp
    CaelumTests.cpp
)
target_include_directories(CaelumTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(CaelumTests PRIVATE Infra Caelum)
target_compile_features(CaelumTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(CaelumTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(CaelumTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(CaelumTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME CaelumTests COMMAND CaelumTests)
