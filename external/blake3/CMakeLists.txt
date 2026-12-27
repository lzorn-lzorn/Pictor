# BLAKE3 C implementation, vendored from the official repository:
#   https://github.com/BLAKE3-team/BLAKE3 (branch master, version 1.8.9)
# Upstream restructured the C build so the hasher logic in blake3.c depends on
# the dispatch, portable, and x86 SIMD translation units below; this source set
# mirrors upstream's "x86-intrinsics" configuration.
add_library(Blake3 STATIC
    blake3.c
    blake3_dispatch.c
    blake3_portable.c
    blake3_sse2.c
    blake3_sse41.c
    blake3_avx2.c
    blake3_avx512.c
)
set_source_files_properties(
    blake3.c
    blake3_dispatch.c
    blake3_portable.c
    blake3_sse2.c
    blake3_sse41.c
    blake3_avx2.c
    blake3_avx512.c
    PROPERTIES LANGUAGE C
)
target_include_directories(Blake3 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
