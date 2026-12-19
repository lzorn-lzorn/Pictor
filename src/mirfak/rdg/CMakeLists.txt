# MirfakRDG — 帧图(依赖/拓扑/生命周期/别名/屏障)
add_library(MirfakRDG STATIC
    RDG.cpp
)
add_library(mirfak::MirfakRDG ALIAS MirfakRDG)
target_include_directories(MirfakRDG PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakRDG PUBLIC cxx_std_23)
target_link_libraries(MirfakRDG PUBLIC Infra Rhi)
if(MSVC)
    target_compile_options(MirfakRDG PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakRDG PRIVATE -Wall -Wextra)
endif()
