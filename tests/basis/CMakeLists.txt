# BasisTests — cooktexture GPU 压缩步骤(BasisCompressor)契约测试
# (自包含断言骨架, 无第三方框架).
#
# 覆盖: RGBA8 → UASTC/ETC1S KTX2 编码 / 容器元数据 / 解码误差容差 /
# 尺寸契约(4 倍数 / 1x1 / 3x3) / sRGB 选项 / 确定性 / 资产系统往返。
# UASTC 像素验证经 libktx 直接解码(infra::texture::readKtxRgba8Pixels 仅
# 覆盖 ETC1S/BasisLZ 路径, 见 BasisTests.cpp 文件头注记)。
add_executable(BasisTests
    TestMain.cpp
    BasisTests.cpp
)
target_include_directories(BasisTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
# InfraTexture: infra::texture(容器校验/像素读取/资产集成注册); 任务指定
# 链接集为 InfraCookTexture ktx Infra, 此处补 InfraTexture 以满足
# loadContainerFromMemory / readKtxRgba8Pixels / registerAssetIntegration。
target_link_libraries(BasisTests PRIVATE InfraCookTexture InfraTexture ktx Infra)
target_compile_features(BasisTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(BasisTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(BasisTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(BasisTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME BasisTests COMMAND BasisTests)
