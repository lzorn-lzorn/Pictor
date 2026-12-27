# AudioCookTests — infra/asset/audiocook 音频资产模块契约测试(自包含断言骨架).
#
# 覆盖: WAV 构建/解析往返(PCM8/PCM16/Float32, 1s 440Hz 正弦抽查) /
# 拒收路径(截断头、坏魔数、data 先于 fmt、ADPCM 标签、data 尺寸越界) /
# AudioData serde 往返 / 翻译器认领与翻译 / 限额 / codec 直载往返。
# 链接 InfraAudioCook + Infra(资产信封/容器/反射), 静态核心直接运行。
add_executable(AudioCookTests
    TestMain.cpp
    AudioTests.cpp
)
target_include_directories(AudioCookTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(AudioCookTests PRIVATE InfraAudioCook Infra)
target_compile_features(AudioCookTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(AudioCookTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(AudioCookTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(AudioCookTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME AudioCookTests COMMAND AudioCookTests)
