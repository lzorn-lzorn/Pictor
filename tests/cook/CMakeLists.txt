# CookTests — cooktexture / cookmesh 契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: 尺寸规范化/mip 链/颜色空间/图集打包 与 焊接/法线/切线/QEM 简化/
# LOD 链/凸包, 以及三类二进制序列化往返。链接静态核心直接运行。
add_executable(CookTests
    TestMain.cpp
    CookTests.cpp
)
target_include_directories(CookTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(CookTests PRIVATE InfraCookTexture InfraCookMesh Infra)
target_compile_features(CookTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(CookTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(CookTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(CookTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME CookTests COMMAND CookTests)
