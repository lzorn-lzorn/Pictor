# math — 数学基础(标量工具/向量/矩阵/四元数/变换/颜色/几何/哈希)
# 与快速近似(MathFast)/半精度(Float16)/SIMD 快速路径(Simd)/色彩空间/
# 双四元数, 全部 header-only, 仅依赖 InfraCommon(include 路径)。
#
# 注意: Hash.hpp 依赖 header-only 的字符串视图/定长串类型(infra/string/impl),
# 该依赖为纯头文件依赖(无链接依赖); 由于 InfraString 反向依赖 InfraMath, 此处
# 不能声明对 InfraString 的链接依赖, 以免形成循环。Hash 实际上是字符串层的
# 关注点, 放在 math 仅为统一哈希入口, 后续可考虑迁移到 string 模块。
#
# SIMD: PICTOR_SIMD 控制 4x4 矩阵快速路径的指令集。
#   - x86-64: 注入 -mavx2 -mfma(MSVC: /arch:AVX2); 关闭则退化为 SSE2 基线
#   - arm64:  NEON 为指令集基线, 无需额外选项
#   - 确定性: SIMD 的 + - * 与标量逐位一致; FMA 收缩仅影响末位 ULP(见
#     MathCommon.hpp 的确定性契约)。
add_subdirectory(units)

add_library(InfraMath INTERFACE
        MathCommon.hpp
        MathFast.hpp
        Float16.hpp
        Simd.hpp
        Vector.hpp
        Matrix.hpp
        Quaternion.hpp
        Transform.hpp
        Geometry.hpp
        Color.hpp
        ColorSpace.hpp
        DualQuaternion.hpp
        Hash.hpp
)

option(PICTOR_SIMD "Enable SIMD fast paths for Mat4 math (AVX2+FMA on x86-64)" ON)

target_include_directories(InfraMath INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraMath INTERFACE cxx_std_23)

if(PICTOR_SIMD)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
        if(MSVC)
            # /arch:AVX2 是 cl.exe 的 C++ 代码生成选项; 用 COMPILE_LANGUAGE 收窄到
            # CXX, 避免经 InfraContainers → InfraTask 泄漏给 ASM_MASM 汇编器
            # (ml64 不认该选项, 报 A4018)。
            target_compile_options(InfraMath INTERFACE
                $<$<COMPILE_LANGUAGE:CXX>:/arch:AVX2>)
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(InfraMath INTERFACE -mavx2 -mfma)
        endif()
    endif()
endif()

target_link_libraries(InfraMath INTERFACE InfraCommon InfraUnits)
