# InfraDataTable — 数据表资产模块(CSV/Excel 翻译 + 列式 IR + 主键索引).
# 独立 STATIC 模块(不进 Infra 伞形目标): 游戏/编辑器按需链接.
# PRIVATE 依赖 csv-parser(header-only)/OpenXLSX; 公共头不暴露第三方类型.
add_library(InfraDataTable STATIC
    TableData.cpp
    TableWorkbook.cpp
    CsvTableTranslator.cpp
    AssetBinding.cpp
)
target_include_directories(InfraDataTable PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraDataTable PUBLIC cxx_std_23)
target_link_libraries(InfraDataTable PUBLIC InfraAssetApi)
if(MSVC)
    target_compile_options(InfraDataTable PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(InfraDataTable PRIVATE -Wall -Wextra)
endif()

# ---- csv-parser: vendored 全源码构建(上游 AGENTS.md: single_include/csv.hpp
# 是占位 shim, 必须构建库; 库目标 csv 经其顶层 CMake 定义) ----
set(CSV_DEVELOPER OFF CACHE BOOL "" FORCE)
set(CSV_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(CSV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CSV_BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(CSV_BUILD_INDEXED_EDITOR OFF CACHE BOOL "" FORCE)
set(CSV_BUILD_SINGLE_INCLUDE_TEST OFF CACHE BOOL "" FORCE)
set(CSV_ENABLE_THREADS OFF CACHE BOOL "" FORCE)
set(CSV_ENABLE_MODULE OFF CACHE BOOL "" FORCE)
set(CSV_ENABLE_READER_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../external/csv-parser
                 ${CMAKE_CURRENT_BINARY_DIR}/csv-parser
                 EXCLUDE_FROM_ALL)
target_link_libraries(InfraDataTable PRIVATE csv)

# ---- OpenXLSX: XLSX 翻译器依赖(可选; 缺省开启) ----
# 注意: OpenXLSX 的 CMake 在本地缺包时经 FetchContent 拉取 miniz/nowide
# (需要网络访问 GitHub); pugixml 强制指向仓库 vendored 副本(免一次拉取,
# 且与本模块/引擎其它模块同版本)。配置/网络受限时可
# -DPICTOR_DATATABLE_WITH_OPENXLSX=OFF 降级构建(XLSX 翻译器缺席,
# CSV 翻译器与 codec 不受影响, 经 INFRA_DATATABLE_NO_OPENXLSX 通知消费方).
option(PICTOR_DATATABLE_WITH_OPENXLSX
       "Build the XLSX data-table translator (requires OpenXLSX)" ON)
if(PICTOR_DATATABLE_WITH_OPENXLSX AND NOT TARGET OpenXLSX)
    set(OPENXLSX_CREATE_DOCS OFF CACHE BOOL "" FORCE)
    set(OPENXLSX_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
    set(OPENXLSX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(OPENXLSX_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    # vendored pugixml 1.16(OpenXLSX 要求 >= 1.15); 关闭其 install 规则防污染.
    set(FETCHCONTENT_SOURCE_DIR_PUGIXML_FETCH
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../../external/pugixml
        CACHE PATH "vendored pugixml source for OpenXLSX" FORCE)
    set(PUGIXML_INSTALL OFF CACHE BOOL "" FORCE)
    # vendored miniz(上游 cmake_minimum_required 3.0, 与 CMake 4.x 不兼容,
    # 已修正为 3.5): 免网络拉取并保证 configure 可通过
    set(FETCHCONTENT_SOURCE_DIR_MINIZ_FETCH
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../../external/miniz
        CACHE PATH "vendored miniz source for OpenXLSX" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../external/OpenXLSX
                     ${CMAKE_CURRENT_BINARY_DIR}/OpenXLSX
                     EXCLUDE_FROM_ALL)
endif()
if(TARGET OpenXLSX)
    target_sources(InfraDataTable PRIVATE XlsxTableTranslator.cpp)
    target_link_libraries(InfraDataTable PRIVATE OpenXLSX)
    # OpenXLSX 头(XLXmlParser.hpp)内联使用 pugixml.hpp, 而其 pugixml 依赖是
    # PRIVATE 的、不透传 include 目录 → 本 TU 显式指向 vendored 副本.
    target_include_directories(InfraDataTable PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../../external/pugixml/src)
else()
    if(PICTOR_DATATABLE_WITH_OPENXLSX)
        message(WARNING "InfraDataTable: OpenXLSX target unavailable - building "
                        "without the XLSX translator (CSV translator + codec intact).")
    else()
        message(STATUS "InfraDataTable: OpenXLSX disabled "
                       "(PICTOR_DATATABLE_WITH_OPENXLSX=OFF) - XLSX translator excluded.")
    endif()
    target_compile_definitions(InfraDataTable PUBLIC INFRA_DATATABLE_NO_OPENXLSX)
endif()
