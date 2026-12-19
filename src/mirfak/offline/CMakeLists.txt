# MirfakOffline — headless 会话 / 图像输出
add_library(MirfakOffline STATIC
    ImageSink.cpp
    OfflineSession.cpp
)
add_library(mirfak::MirfakOffline ALIAS MirfakOffline)
target_include_directories(MirfakOffline PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakOffline PUBLIC cxx_std_23)
target_link_libraries(MirfakOffline PUBLIC Infra Rhi MirfakCore MirfakRender)
if(MSVC)
    target_compile_options(MirfakOffline PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakOffline PRIVATE -Wall -Wextra)
endif()
