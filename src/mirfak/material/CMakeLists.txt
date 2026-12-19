# MirfakMaterial — 材质模板/实例/绑定(UBO 打包 + BindGroup)
add_library(MirfakMaterial STATIC
    Material.cpp
    MaterialBinder.cpp
)
add_library(mirfak::MirfakMaterial ALIAS MirfakMaterial)
target_include_directories(MirfakMaterial PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakMaterial PUBLIC cxx_std_23)
target_link_libraries(MirfakMaterial PUBLIC Infra Rhi MirfakCore MirfakShaders)
if(MSVC)
    target_compile_options(MirfakMaterial PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakMaterial PRIVATE -Wall -Wextra)
endif()
