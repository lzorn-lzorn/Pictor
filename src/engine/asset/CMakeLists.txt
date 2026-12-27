# EngineAsset — 引擎侧资产模块: 组装 infra/asset 服务 + 显式注册全部集成.
add_library(EngineAsset STATIC
    AssetModule.cpp
)
add_library(pictor::EngineAsset ALIAS EngineAsset)
target_include_directories(EngineAsset PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(EngineAsset PUBLIC Infra InfraTexture InfraAudioCook InfraSkeleton InfraDataTable Caelum)
target_compile_features(EngineAsset PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(EngineAsset PRIVATE /W4 /utf-8)
else()
    target_compile_options(EngineAsset PRIVATE -Wall -Wextra)
endif()
