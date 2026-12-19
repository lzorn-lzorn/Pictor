# infra/image — 图片文件解码(vendored stb_image, 单头库).
add_library(InfraImage STATIC ImageFile.cpp)
target_include_directories(InfraImage PUBLIC ../.. ../../../external)
target_compile_features(InfraImage PUBLIC cxx_std_23)
