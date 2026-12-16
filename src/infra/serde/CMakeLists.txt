# InfraSerde — serialization framework: format-agnostic core (SerdeADT /
# SerdeEngine / SerdeReflect / SerdeServer, header-only) plus the INI backend,
# which doubles as the standalone configuration-file parser.
#
# impl/SerdeCompileSmoke.cpp 是编译期守门: 它实例化 JSON/TOML/INI 三个后端与
# 工厂/反射转换的最小引用集合, 任何链接 InfraSerde 的构建都会强制编译这些
# 公共头, 使头级编译阻断(如 vendor json 的检测宏查找错位)在构建期即暴露。
# OBJECT 库: 目标文件由伞形目标 Infra(共享库)整体打包, 不再独立归档.
add_library(InfraSerde OBJECT
        parser/Ini.cpp
        parser/IniFile.cpp
        impl/SerdeCompileSmoke.cpp
)

# Expose the src root so consumers include headers with the "infra/" prefix,
# e.g. #include "infra/serde/parser/Ini.hpp" / #include <infra/serde/Serde.hpp>.
target_include_directories(InfraSerde PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)

target_link_libraries(InfraSerde PUBLIC InfraCommon InfraContainers)
target_compile_features(InfraSerde PUBLIC cxx_std_23)

# 反射注册宏(Reflect.hpp)使用 __VA_OPT__, vendor json/toml 的检测宏也依赖
# 符合标准的预处理器; PUBLIC 同时覆盖本目标自身的编译(SerdeCompileSmoke)
# 与所有消费方。
if(MSVC)
    target_compile_options(InfraSerde PUBLIC /Zc:preprocessor)
endif()
