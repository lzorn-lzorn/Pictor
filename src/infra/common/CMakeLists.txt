# InfraCommon — shared low-level building blocks used across the infra modules
# (e.g. SIMDControlByte / BasicTools / Url). 头部为 header-only(INTERFACE);
# Url 为唯一编译单元, 由 InfraCommonUrl(OBJECT)承载, 目标文件经伞形目标
# Infra 聚合(见 src/infra/CMakeLists.txt).
add_library(InfraCommon INTERFACE
        Common.hpp
        SIMDControlByte.hpp
        Basic.hpp
        Exception.hpp
        AtomicShared.hpp
        Export.hpp
        Url.hpp
)

# Expose the src root so consumers include headers with the "infra/" prefix,
# e.g. #include <infra/common/SIMDControlByte.hpp>.
target_include_directories(InfraCommon INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraCommon INTERFACE cxx_std_23)

# InfraCommonUrl — Url 实现(全引擎通用资源定位器; FNV-1a64 哈希复用
# infra/math/Hash.hpp, header-only, 无链接依赖).
add_library(InfraCommonUrl OBJECT
    Url.cpp
)

target_include_directories(InfraCommonUrl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(InfraCommonUrl PUBLIC InfraCommon)
target_compile_features(InfraCommonUrl PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraCommonUrl PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraCommonUrl PRIVATE -Wall -Wextra)
endif()
