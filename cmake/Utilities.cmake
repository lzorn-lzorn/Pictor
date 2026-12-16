# =============================================================================
# Utilities.cmake — Pictor 项目级 CMake 工具函数集
# =============================================================================
#
# 本文件只定义可复用的工具函数, 不创建任何目标、不设置任何全局变量。
# 根 CMakeLists.txt 在添加任何子模块之前 include 本文件, 因此全部子模块
# 在配置期即可调用这里定义的函数。
#
# 函数文档统一使用以下标签(按适用情况填写, 不适用则不写):
#   @brief  一句话说明函数作用
#   @param  逐个说明每个参数
#   @return 返回值说明; 无返回值时说明产生的副作用
#   @notice 注意事项 / 陷阱 / 与其它函数的配合方式
#   @usage  最小调用示例

# -----------------------------------------------------------------------------
# pictor_enable_pic — 为目标开启位置无关代码(PIC)
# -----------------------------------------------------------------------------
function(pictor_enable_pic)
    # @brief  为给定目标开启 POSITION_INDEPENDENT_CODE, 使其目标文件可并入共享库。
    #
    # @param  ARGN  一个或多个 CMake 目标名; 通常为 OBJECT / STATIC 库, 这些库的
    #               对象随后会以 whole-object 方式进入某个 SHARED/MODULE 库。
    #
    # @return 无返回值; 副作用: 每个目标的 POSITION_INDEPENDENT_CODE 属性被置为
    #         ON, 该目标编译出的对象全部带位置无关代码。
    #
    # @notice x86_64 上非 PIC 对象无法进入共享库(链接期报 R_X86_64_32 类重定位
    #         错误), 因此对象要并入 .so/.dylib 前必须先过本函数; arm64/aarch64
    #         编译器本就默认生成 PIC, 此设置只是显式声明, 不引入额外开销。
    #         对 INTERFACE 库本函数无效(它没有对象文件)。
    #
    # @usage  pictor_enable_pic(InfraFunctions InfraMemory InfraTask)
    #         # 之后这些库的对象可安全并入 Infra 共享库。

    foreach(_pictor_pic_target IN LISTS ARGN)
        if(NOT TARGET "${_pictor_pic_target}")
            message(FATAL_ERROR
                "pictor_enable_pic: '${_pictor_pic_target}' is not a CMake target.")
        endif()
        set_target_properties(${_pictor_pic_target} PROPERTIES
            POSITION_INDEPENDENT_CODE ON)
    endforeach()
endfunction()
