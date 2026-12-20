# ============================================================================
# ApplyKtxPatches.cmake — configure 期给 vendored KTX-Software 应用裁剪补丁
# ============================================================================
#
# 背景: 引擎只消费 KTX 的"解释侧"(容器解析/校验/basis 转码/转码后重写),
# 上游 CMake 无开关地全量编译编码侧(basisu_encoder 24 个编码 TU + astcenc)。
# 补丁效果: 新增 basisu_transcoder 目标(转码 + miniz + zstd)与选项
# KTX_FEATURE_ASTC / KTX_FEATURE_BASISU_ENCODE, 编码器整体可裁剪
# (见 intermediate/asset-pipeline-2026-12-20.md §14)。
#
# 为什么在 configure 期应用: KTX-Software 是 git submodule, 直接改其工作树
# 会在重新拉取/新机器上丢失。本脚本在每次 configure 时检查标记并幂等应用,
# 保证任何机器上 `git submodule update` 后构建结果一致。
#
# 契约: 上游版本变更导致锚点不匹配时, 本脚本以 FATAL_ERROR 显式失败
# (而非静默产出未裁剪构建), 提示更新本文件。

# ---- 幂等标记检查 ----
function(check_ktx_patches_applied KTX_ROOT)
    file(READ "${KTX_ROOT}/lib/CMakeLists.txt" LibContent)
    file(READ "${KTX_ROOT}/external/basis_universal/CMakeLists.txt" BasisuContent)
    if(LibContent MATCHES "KTX_FEATURE_BASISU_ENCODE"
       AND BasisuContent MATCHES "basisu_transcoder"
       AND EXISTS "${KTX_ROOT}/external/basis_universal/transcoder/basisu_miniz_impl.cpp")
        set(KTX_PATCHES_APPLIED TRUE PARENT_SCOPE)
    else()
        set(KTX_PATCHES_APPLIED FALSE PARENT_SCOPE)
    endif()
endfunction()

# ---- 锚点替换(锚点缺失 → 显式失败) ----
function(ktx_require_replace CONTENT_VAR ANCHOR REPLACEMENT)
    set(Content "${${CONTENT_VAR}}")
    string(FIND "${Content}" "${ANCHOR}" AnchorPos)
    if(AnchorPos EQUAL -1)
        message(FATAL_ERROR
            "KTX-Software 裁剪补丁锚点未命中(上游版本已变):\n${ANCHOR}\n"
            "请更新 cmake/ApplyKtxPatches.cmake 以适配新的 KTX-Software 版本。")
    endif()
    string(REPLACE "${ANCHOR}" "${REPLACEMENT}" Content "${Content}")
    set(${CONTENT_VAR} "${Content}" PARENT_SCOPE)
endfunction()

function(apply_ktx_patches KTX_ROOT)
    check_ktx_patches_applied("${KTX_ROOT}")
    if(KTX_PATCHES_APPLIED)
        return()
    endif()

    set(LibFile "${KTX_ROOT}/lib/CMakeLists.txt")
    set(BasisuFile "${KTX_ROOT}/external/basis_universal/CMakeLists.txt")
    set(MinizImpl "${KTX_ROOT}/external/basis_universal/transcoder/basisu_miniz_impl.cpp")

    # ============ 1. lib/CMakeLists.txt ============
    file(READ "${LibFile}" Content)

    # 1.1 新增两个裁剪选项
    ktx_require_replace(Content
        "option( LIBKTX_FEATURE_ETC_UNPACK \"ETC decoding support.\" ON )"
        "option( LIBKTX_FEATURE_ETC_UNPACK \"ETC decoding support.\" ON )\n# ---- Pictor patch begin: 引擎只消费\"解释侧\", 编码器可裁剪 ----\noption( KTX_FEATURE_ASTC \"Build ASTC encoder support.\" ON )\noption( KTX_FEATURE_BASISU_ENCODE \"Build Basis Universal encoder support.\" ON )\n# ---- Pictor patch end ----")

    # 1.2 MAIN_SRC 移除 astc_codec.cpp(改为条件追加)
    ktx_require_replace(Content
        "    src/astc_codec.cpp\n    src/basis_sgd.h"
        "    src/basis_sgd.h")

    ktx_require_replace(Content
        "\n)\n\nif (LIBKTX_FEATURE_ETC_UNPACK)"
        "\n)\n\n# ---- Pictor patch begin: ASTC 编码器可裁剪(入口全在 astc_codec.cpp) ----\nif (KTX_FEATURE_ASTC)\nlist(APPEND LIBKTX_MAIN_SRC src/astc_codec.cpp)\nendif()\n# ---- Pictor patch end ----\n\nif (LIBKTX_FEATURE_ETC_UNPACK)")

    # 1.3 full 库: basis 编码器源与依赖按开关
    ktx_require_replace(Content
        "    add_library( ktx \${LIB_TYPE}\n        \${LIBKTX_MAIN_SRC}\n        src/basis_encode.cpp\n        src/writer1.c\n        src/writer2.c\n    )\n    common_libktx_settings(ktx 1 \${LIB_TYPE})\n    add_lib_dependencies(ktx basisu_encoder)\n    add_lib_dependencies(ktx dfdutils)"
        "    add_library( ktx \${LIB_TYPE}\n        \${LIBKTX_MAIN_SRC}\n        src/writer1.c\n        src/writer2.c\n    )\n    common_libktx_settings(ktx 1 \${LIB_TYPE})\n    add_lib_dependencies(ktx basisu_transcoder)\n    add_lib_dependencies(ktx dfdutils)\n    # ---- Pictor patch begin: basis 编码器可裁剪 ----\n    if (KTX_FEATURE_BASISU_ENCODE)\n    target_sources(ktx PRIVATE src/basis_encode.cpp)\n    add_lib_dependencies(ktx basisu_encoder)\n    endif()\n    # ---- Pictor patch end ----")

    # 1.4 ktx_read 依赖
    ktx_require_replace(Content
        "    common_libktx_settings(ktx_read 0 \${LIB_TYPE})\n    add_lib_dependencies(ktx_read basisu_encoder)\n    add_lib_dependencies(ktx_read dfdutils)"
        "    common_libktx_settings(ktx_read 0 \${LIB_TYPE})\n    add_lib_dependencies(ktx_read basisu_transcoder)\n    add_lib_dependencies(ktx_read dfdutils)\n    # ---- Pictor patch begin: basis 编码器可裁剪 ----\n    if (KTX_FEATURE_BASISU_ENCODE)\n    add_lib_dependencies(ktx_read basisu_encoder)\n    endif()\n    # ---- Pictor patch end ----")

    # 1.5 ASTC 子目录
    ktx_require_replace(Content
        "set(BUILD_SHARED_LIBS OFF)\nadd_subdirectory(../external/astc-encoder astc-encoder)\nset(BUILD_SHARED_LIBS \${BUILD_SHARED_LIBS_RESET})"
        "set(BUILD_SHARED_LIBS OFF)\n# ---- Pictor patch begin: ASTC 编码器可裁剪 ----\nif (KTX_FEATURE_ASTC)\nadd_subdirectory(../external/astc-encoder astc-encoder)\nendif()\n# ---- Pictor patch end ----\nset(BUILD_SHARED_LIBS \${BUILD_SHARED_LIBS_RESET})")

    # 1.6 set_property foreach
    ktx_require_replace(Content
        "foreach(ASTCENC_LIB_TARGET \${ASTCENC_LIB_TARGETS})\n    set_property(TARGET \${ASTCENC_LIB_TARGET} PROPERTY POSITION_INDEPENDENT_CODE ON)\n    target_compile_definitions("
        "# ---- Pictor patch begin: ASTC 编码器可裁剪 ----\nif (KTX_FEATURE_ASTC)\nforeach(ASTCENC_LIB_TARGET \${ASTCENC_LIB_TARGETS})\n    set_property(TARGET \${ASTCENC_LIB_TARGET} PROPERTY POSITION_INDEPENDENT_CODE ON)\n    target_compile_definitions(")
    ktx_require_replace(Content
        "        \$<\$<AND:\${is_clangcl},\$<VERSION_GREATER_EQUAL:\$<CXX_COMPILER_VERSION>,17.0.3>>:_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR>\n    )\nendforeach()"
        "        \$<\$<AND:\${is_clangcl},\$<VERSION_GREATER_EQUAL:\$<CXX_COMPILER_VERSION>,17.0.3>>:_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR>\n    )\nendforeach()\nendif()\n# ---- Pictor patch end ----")

    # 1.7 两个 add_lib_dependencies foreach
    ktx_require_replace(Content
        "if(LIBKTX_VERSION_FULL)\n    foreach(ASTCENC_LIB_TARGET \${ASTCENC_LIB_TARGETS})\n        add_lib_dependencies(ktx \${ASTCENC_LIB_TARGET})\n    endforeach()\nendif()\nif(LIBKTX_VERSION_READ_ONLY)\n    foreach(ASTCENC_LIB_TARGET \${ASTCENC_LIB_TARGETS})\n        add_lib_dependencies(ktx_read \${ASTCENC_LIB_TARGET})\n    endforeach()\nendif()"
        "if(LIBKTX_VERSION_FULL)\n    if (KTX_FEATURE_ASTC)\n    foreach(ASTCENC_LIB_TARGET \${ASTCENC_LIB_TARGETS})\n        add_lib_dependencies(ktx \${ASTCENC_LIB_TARGET})\n    endforeach()\n    endif()\nendif()\nif(LIBKTX_VERSION_READ_ONLY)\n    if (KTX_FEATURE_ASTC)\n    foreach(ASTCENC_LIB_TARGET \${ASTCENC_LIB_TARGETS})\n        add_lib_dependencies(ktx_read \${ASTCENC_LIB_TARGET})\n    endforeach()\n    endif()\nendif()")

    file(WRITE "${LibFile}" "${Content}")

    # ============ 2. basis_universal/CMakeLists.txt ============
    file(READ "${BasisuFile}" Content)
    ktx_require_replace(Content
        "# Create the static library\nadd_library(basisu_encoder STATIC \${ENCODER_LIB_SRC_LIST})"
        "# ---- Pictor patch begin ----\n# 引擎只消费\"解释侧\"(basis 转码): 独立 transcoder-only 目标(转码 + miniz + zstd),\n# 供宿主按需链接; 编码器目标仅在 KTX_FEATURE_BASISU_ENCODE 下被 libktx 引用。\nset(TRANSCODER_LIB_SRC_LIST\ntranscoder/basisu_transcoder.cpp\ntranscoder/basisu_miniz_impl.cpp)\nif (BASISU_ZSTD)\nset(TRANSCODER_LIB_SRC_LIST \${TRANSCODER_LIB_SRC_LIST} zstd/zstd.c)\nendif()\nadd_library(basisu_transcoder STATIC \${TRANSCODER_LIB_SRC_LIST})\ntarget_include_directories(basisu_transcoder INTERFACE\n\$<BUILD_INTERFACE:\${CMAKE_CURRENT_SOURCE_DIR}>\n\$<BUILD_INTERFACE:\${CMAKE_CURRENT_SOURCE_DIR}/zstd>)\nif (EMSCRIPTEN)\ntarget_compile_definitions(basisu_transcoder PUBLIC BASISU_SUPPORT_SSE=0)\nelse()\ntarget_compile_definitions(basisu_transcoder PUBLIC\nBASISU_SUPPORT_SSE=\$<IF:\$<BOOL:\${BASISU_SSE}>,1,0>)\nendif()\ntarget_compile_definitions(basisu_transcoder PRIVATE \"BASISD_SUPPORT_KTX2_ZSTD=\$<IF:\$<BOOL:\${BASISU_ZSTD}>,1,0>\")\n# ---- Pictor patch end ----\n\n# Create the static library\nadd_library(basisu_encoder STATIC \${ENCODER_LIB_SRC_LIST})")
    file(WRITE "${BasisuFile}" "${Content}")

    # ============ 3. miniz 实现 TU(原由编码器 TU 提供) ============
    if(NOT EXISTS "${MinizImpl}")
        file(WRITE "${MinizImpl}"
"// Pictor patch: miniz(buminiz 命名空间)实现单独成 TU.
// libktx 的 ZLIB 超压缩路径(miniz_wrapper.cpp)依赖这些符号; 原由
// basisu_encoder 的编码器 TU(basisu_comp.cpp 等)提供 —— 编码器裁剪后,
// 解释侧(transcoder)目标需要本文件补齐, 否则 ZLIB 超压缩 KTX2 无法读写。
#include \"../encoder/basisu_miniz.h\"
")
    endif()

    message(STATUS "KTX-Software: 裁剪补丁已应用(解释侧; 编码器按 KTX_FEATURE_* 裁剪)")
endfunction()
