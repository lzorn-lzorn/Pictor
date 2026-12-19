# MirfakTests — mirfak CPU 侧单元测试(零 GPU 依赖: 图算法/打包/几何/UI/图像输出).
#
# 复用 tests/TestFramework.h(include 根为 ${CMAKE_SOURCE_DIR}/tests);
# 与 InfraTests 相同的注册/断言/报告机制, 独立可执行目标.
add_executable(MirfakTests
    TestMain.cpp
    RDGTests.cpp
    MaterialTests.cpp
    SceneTests.cpp
    UITests.cpp
    OfflineImageTests.cpp
)
target_link_libraries(MirfakTests PRIVATE Mirfak)
target_include_directories(MirfakTests PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_features(MirfakTests PRIVATE cxx_std_23)
if(MSVC)
    target_compile_options(MirfakTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakTests PRIVATE -Wall -Wextra)
endif()
