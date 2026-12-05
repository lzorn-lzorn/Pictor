# math — hash algorithms (xxHash64 / FNV-1a / finalizers / transparent hash),
# header-only. Hash.hpp 依赖 header-only 的字符串视图/定长串类型(无链接依赖),
# 故本目标仅链接 InfraCommon(include 路径)。
add_library(InfraMath INTERFACE
        Hash.hpp
)

target_include_directories(InfraMath INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraMath INTERFACE cxx_std_23)

target_link_libraries(InfraMath INTERFACE InfraCommon)
