# math — 数学基础(向量/矩阵/四元数/颜色)与哈希算法(xxHash64 / FNV-1a / 终结器),
# 全部 header-only, 仅依赖 InfraCommon(include 路径)。
#
# 注意: Hash.hpp 依赖 header-only 的字符串视图/定长串类型(infra/string/detail),
# 该依赖为纯头文件依赖(无链接依赖); 由于 InfraString 反向依赖 InfraMath, 此处
# 不能声明对 InfraString 的链接依赖, 以免形成循环。Hash 实际上是字符串层的
# 关注点, 放在 math 仅为统一哈希入口, 后续可考虑迁移到 string 模块。
add_library(InfraMath INTERFACE
        MathCommon.hpp
        Vector.hpp
        Matrix.hpp
        Quaternion.hpp
        Geometry.hpp
        Color.hpp
        Hash.hpp
)

target_include_directories(InfraMath INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraMath INTERFACE cxx_std_23)

target_link_libraries(InfraMath INTERFACE InfraCommon)
