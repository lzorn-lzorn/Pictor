# tests — 测试根(开关: -DPICTOR_BUILD_TESTS=ON, 目标 AssetTests; EXCLUDE_FROM_ALL,
# 不进入默认构建).
add_subdirectory(asset)
add_subdirectory(caelum)
add_subdirectory(functions)
add_subdirectory(infra)
add_subdirectory(reflect)
add_subdirectory(units)
add_subdirectory(watchdog)
