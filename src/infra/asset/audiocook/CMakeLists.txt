# InfraAudioCook — 音频资产模块(WAV 解析 → AudioData IR + codec + 翻译器;
# Opus/MP3/FLAC 编码器显式不在 v1 范围, 见 WavAudio.hpp 扩展说明).
# 独立 STATIC 模块(不进 Infra 伞形目标): 游戏/编辑器按需链接.
# 无第三方依赖: WAV 解析与 AudioData 负载序列化(serde binary)全部自研.
add_library(InfraAudioCook STATIC
    AudioData.cpp
    WavAudio.cpp
    WavTranslator.cpp
    AudioAssetBinding.cpp
)
target_include_directories(InfraAudioCook PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraAudioCook PUBLIC cxx_std_23)
target_link_libraries(InfraAudioCook PUBLIC InfraAssetApi)
if(MSVC)
    target_compile_options(InfraAudioCook PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(InfraAudioCook PRIVATE -Wall -Wextra)
endif()
