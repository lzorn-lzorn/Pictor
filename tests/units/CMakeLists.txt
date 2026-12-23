# UnitsTests — infra/math/units 单位系统契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: 维度/单位换算与字面量 / 四则与量纲乘积(kg×m/s²=N、m/s 等) /
# 世界存量常量(WorldUnits)/ 物理引擎桥(toSi/fromSi)。纯 header-only,
# 无运行期依赖, headless。
add_executable(UnitsTests
    TestMain.cpp
    UnitsTests.cpp
    PhysicsBridgeTests.cpp
)
target_include_directories(UnitsTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_compile_features(UnitsTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(UnitsTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(UnitsTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(UnitsTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME UnitsTests COMMAND UnitsTests)
