# watchdog — 端到端冒烟测试(EXCLUDE_FROM_ALL, 开关 PICTOR_BUILD_TESTS=ON):
# 心跳/检查点/共享日志双写/线程死亡判定与恢复/优雅停止/进程崩溃接管.
add_executable(WatchdogSmokeTest EXCLUDE_FROM_ALL
    WatchdogSmokeTest.cpp
)
target_include_directories(WatchdogSmokeTest PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(WatchdogSmokeTest PRIVATE InfraWatchdogClient)
target_compile_features(WatchdogSmokeTest PRIVATE cxx_std_20)
add_dependencies(WatchdogSmokeTest PictorWatchdog)

if(MSVC)
    target_compile_options(WatchdogSmokeTest PRIVATE /W4 /utf-8)
else()
    target_compile_options(WatchdogSmokeTest PRIVATE -Wall -Wextra)
endif()

# 运行期依赖: PictorWatchdog 可执行文件路径经生成器表达式注入 argv[1]
add_test(NAME WatchdogSmokeTest
         COMMAND WatchdogSmokeTest $<TARGET_FILE:PictorWatchdog>)
set_tests_properties(WatchdogSmokeTest PROPERTIES TIMEOUT 60)
