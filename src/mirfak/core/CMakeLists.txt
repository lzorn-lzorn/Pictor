# MirfakCore — 设备侧缓存集 / 上传 / 设置 / 渲染服务门面 / 独立渲染线程(W4)
add_library(MirfakCore STATIC
    UploadManager.cpp
    TextureRegistry.cpp
    RenderBackend.cpp
    RenderService.cpp
    RenderThread.cpp
    FramePacket.hpp
    RenderThread.hpp
)
add_library(mirfak::MirfakCore ALIAS MirfakCore)
target_include_directories(MirfakCore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakCore PUBLIC cxx_std_23)
target_link_libraries(MirfakCore PUBLIC Infra Rhi)
if(MSVC)
    target_compile_options(MirfakCore PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakCore PRIVATE -Wall -Wextra)
endif()
