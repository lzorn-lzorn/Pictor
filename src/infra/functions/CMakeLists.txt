# InfraFunctions — 通用函数库(GId 实现; Optional / Tag / Delegate / Flag /
# FileWriter / url 等为 header-only 或独立编译单元).
# OBJECT 库: 目标文件由伞形目标 Infra(共享库)整体打包, 不再独立归档.
add_library(InfraFunctions OBJECT
    GId.cpp
    url/Url.cpp
)

# 暴露 src/ 作为 include 根, 使 <infra/functions/...> 前缀可用.
target_include_directories(InfraFunctions PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraFunctions PUBLIC cxx_std_23)

# GId::makeGuid 在 Windows 上经 CoCreateGuid 生成系统 GUID, 需要链接 ole32.
if(WIN32)
    target_link_libraries(InfraFunctions PUBLIC ole32)
endif()

if(MSVC)
    target_compile_options(InfraFunctions PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraFunctions PRIVATE -Wall -Wextra)
endif()
