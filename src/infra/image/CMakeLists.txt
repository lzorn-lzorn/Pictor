# infra/image — 图片文件解码(vendored stb_image, 单头库) + 资产系统集成
# (ImageAssetCodec / ImageSourceTranslator, 经 InfraAsset 显式注册).
add_library(InfraImage STATIC
    ImageFile.cpp
    AssetBinding.cpp
)
target_include_directories(InfraImage PUBLIC ../.. ../../../external)
target_compile_features(InfraImage PUBLIC cxx_std_23)

# 资产集成: infra::image → infra::asset 单向依赖(asset 不感知 image).
# 经 InfraAssetApi(头文件接口)传播: 不把 InfraAsset 对象嵌入本库
# (避免引擎 WHOLE_ARCHIVE 并入时与 Infra 伞形库重复定义).
target_link_libraries(InfraImage PUBLIC InfraAssetApi)
