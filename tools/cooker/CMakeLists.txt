# Cooker — 离线资产烘焙 CLI(无窗口依赖; 复用 infra/asset 全部装配).
#
# 用法: pictor-cooker <source-path> [--out <目录>] [--platform <标签>]
#   遍历目录全部已知源格式, 经 ImportService 导入(翻译 → 管线 → 多产物),
#   产物落 .asset 文件; 汇总统计, 任一致命失败 → 退出码 1。
add_executable(PictorCooker
    CookerMain.cpp
)
target_include_directories(PictorCooker PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(PictorCooker PRIVATE cxx_std_23)
target_link_libraries(PictorCooker PRIVATE
    Infra
    InfraTexture
    InfraAudioCook
    InfraDataTable
    InfraSkeleton
)
set_target_properties(PictorCooker PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
if(MSVC)
    target_compile_options(PictorCooker PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(PictorCooker PRIVATE -Wall -Wextra)
endif()
