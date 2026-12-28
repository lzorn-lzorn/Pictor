# FontCookTests — infra/asset/fontcook 契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: Normal/SDF 构建、去重、度量、图集区域、确定性、序列化往返与拒收、
# 非法输入路径。字体源 C:\Windows\Fonts\arial.ttf(缺失时用例打印 SKIP)。
# FreeType 版本打印用例直接包含 ft2build.h: include 目录取 vendored 源与
# 构建生成目录(ftoption.h/ftconfig.h), 与 platform 模块同一约定。
add_executable(FontCookTests
    TestMain.cpp
    FontCookTests.cpp
)
target_include_directories(FontCookTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src
    ${CMAKE_SOURCE_DIR}/external/freetype/include
    ${CMAKE_BINARY_DIR}/external/freetype/include)
target_link_libraries(FontCookTests PRIVATE InfraFontCook Infra)
target_compile_features(FontCookTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(FontCookTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(FontCookTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(FontCookTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME FontCookTests COMMAND FontCookTests)
