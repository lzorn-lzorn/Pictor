# copy_shader_spv.cmake — Debug 构建把着色器 .spv 拷贝到可执行目录旁
# =============================================================================
# 供 mirfak_configure_shaders 的 MirfakShaderSpvCopy 自定义目标调用:
#   cmake -DINPUT_DIR=<spv 生成目录>
#         -DOUTPUT_DIR=<可执行目录旁 shaders/>
#         -DCONFIG=$<CONFIG>
#         -DCOPY_MAP="src.spv=dst.spv;src2.spv=dst2.spv"
#         -P copy_shader_spv.cmake
# COPY_MAP 按热重载命名约定改名: 源为生成的 <名字>_<阶段>.spv, 目标为
# <清单键>.<阶段>.spv(ShaderLibrary::reloadFromDisk 的扫描约定, 如
# fullscreen_vert.spv → blit.vert.spv)。
# Release 构建不拷贝(嵌入字节为默认路径; 热重载仅为调试/美术迭代演示)。

if(NOT CONFIG STREQUAL "Debug")
    return()
endif()

if(NOT COPY_MAP)
    return()
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")

foreach(_entry IN LISTS COPY_MAP)
    string(REPLACE "=" ";" _kv "${_entry}")
    list(LENGTH _kv _kvn)
    if(NOT _kvn EQUAL 2)
        message(FATAL_ERROR "copy_shader_spv: 非法 COPY_MAP 条目: '${_entry}'")
    endif()
    list(GET _kv 0 _src)
    list(GET _kv 1 _dst)
    if(EXISTS "${INPUT_DIR}/${_src}")
        file(COPY_FILE "${INPUT_DIR}/${_src}" "${OUTPUT_DIR}/${_dst}" ONLY_IF_DIFFERENT)
    else()
        message(WARNING "copy_shader_spv: 源缺失 ${INPUT_DIR}/${_src}, 跳过")
    endif()
endforeach()
