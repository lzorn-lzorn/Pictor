# tests/infra — 平台层基础能力测试(EXCLUDE_FROM_ALL, 开关 PICTOR_BUILD_TESTS=ON):
# PlatformWindowTests: 窗口属性往返 / 策略执行 / 交互式拖动 / 子窗口布局与
# 关系 / 窗口级事件 / 命中测试过滤 / 层级推导;
# PlatformEventBusTests: 平台事件总线接入(方案 B)—— 接线/类型化输入扇出/
# 非输入整包广播 / consumed 截断 / 过滤掩码 / 延迟释放点 / 拆除与重建.
# headless(Mock 后端), 无 SDL 依赖.

add_executable(PlatformWindowTests EXCLUDE_FROM_ALL
    TestMain.cpp
    PlatformWindowTests.cpp
    PlatformEventBusTests.cpp
)
target_include_directories(PlatformWindowTests PRIVATE ${CMAKE_SOURCE_DIR}/src)
# 只链 PlatformCore(平台无关前端 + Null/Mock 后端): 不拉 SDL, headless CI 可用.
target_link_libraries(PlatformWindowTests PRIVATE PlatformCore)
target_compile_features(PlatformWindowTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(PlatformWindowTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(PlatformWindowTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(PlatformWindowTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME PlatformWindowTests COMMAND PlatformWindowTests)
