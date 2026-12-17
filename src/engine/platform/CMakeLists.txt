# GenericPlatform — SDL3-backed platform abstraction (window + events).
add_library(GenericPlatform STATIC
    GenericPlatform.cpp
    GenericWindow.cpp
)

# PUBLIC 暴露 platform/ 与 src/(模块根)两级, 使模块内部与外部都能以
# <engine/platform/...> 前缀引用.
target_include_directories(GenericPlatform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(GenericPlatform PUBLIC SDL3::SDL3)
target_compile_features(GenericPlatform PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(GenericPlatform PRIVATE /W4 /utf-8)
else()
    target_compile_options(GenericPlatform PRIVATE -Wall -Wextra)
endif()
