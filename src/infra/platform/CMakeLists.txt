# GenericPlatform — SDL3-backed platform abstraction (window + events).
#
# SDL3 (vendored under external/SDL) 在本文件内部完成配置: GenericWindow 直接依赖
# SDL3::SDL3, 该目标必须先于 target_link_libraries 存在; 引擎侧 renderer/ 同样
# 使用 SDL3, 直接复用这里创建的 SDL3::SDL3 目标(CMake 目标全局可见, 无需重复配置).
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/SDL "${CMAKE_BINARY_DIR}/external/SDL"
                 EXCLUDE_FROM_ALL)

add_library(GenericPlatform STATIC
        GenericPlatform.cpp
        GenericWindow.cpp
)

# PUBLIC 暴露 platform/ 与 src/(模块根)两级, 使模块内部与外部都能以
# <infra/platform/...> 前缀引用.
target_include_directories(GenericPlatform PUBLIC . ../..)
target_link_libraries(GenericPlatform PUBLIC SDL3::SDL3)
target_compile_features(GenericPlatform PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(GenericPlatform PRIVATE /W4 /utf-8)
else()
    target_compile_options(GenericPlatform PRIVATE -Wall -Wextra)
endif()
