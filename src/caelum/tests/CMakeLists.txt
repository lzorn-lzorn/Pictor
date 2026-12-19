# CaelumTests — caelum UI 框架独立测试目标(零第三方依赖, 自备轻量框架).

add_executable(CaelumTests
    TestMain.cpp
    GeometryTests.cpp
    InvalidationTests.cpp
    FlexLayoutTests.cpp
    TreeTests.cpp
    RoutingTests.cpp
    PaintTests.cpp
    FontServiceTests.cpp
    RegressionTests.cpp
    UiLoaderTests.cpp
)

target_link_libraries(CaelumTests PRIVATE caelum::Caelum)
target_include_directories(CaelumTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(CaelumTests PRIVATE cxx_std_23)

# CaelumBench — 微基准(§15.4: 纳秒目标以数据仲裁).
add_executable(CaelumBench BenchmarkMain.cpp)
target_link_libraries(CaelumBench PRIVATE caelum::Caelum)
target_include_directories(CaelumBench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(CaelumBench PRIVATE cxx_std_23)

if(MSVC)
    target_compile_options(CaelumTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(CaelumTests PRIVATE -Wall -Wextra)
endif()
