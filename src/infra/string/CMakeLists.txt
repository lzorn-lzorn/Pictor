# string — string library:
#   String.hpp is the single public entry (U8String/U16String/U32String aliases,
#   literals, and the full API map). Public headers live at this directory level;
#   internal implementation lives in impl/ split by function:
#     impl/storage/    Allocator / Policies (allocation & storage policies)
#     impl/iterator/   CodePointIterator (code point iteration, honest categories)
#     impl/tables/     unicode_tables (Unicode heavy table data, cold TU)
#   BasicString (24B tri-state owning string: SSO / unique heap / COW heap)
#   StringView (non-owning view, char_traits fast paths)
#   FixedString (compile-time fixed capacity, constexpr friendly)
#   InternTable / InternedString (global interning, index comparison)
#   StringAlgo (Python-aligned algorithms + concatenate, zero implicit allocation,
#               unified delimiter-driven split family)
#   Unicode / Transcode (UTF-8/16/32 codecs, validation, detection)
#   Parse (number parse/format); 哈希统一在 infra/math/Hash.hpp
#   Classify / CaseMap / Normalize (Unicode heavy tables, M6)
# depends on common + math.
add_library(InfraString INTERFACE
        String.hpp
        UtfEncoding.md
        Unicode.hpp
        StringView.hpp
        BasicString.hpp
        FixedString.hpp
        InternedString.hpp
        InternTable.hpp
        StringAlgo.hpp
        Transcode.hpp
        Parse.hpp
        Classify.hpp
        CaseMap.hpp
        Normalize.hpp
        impl/storage/Allocator.hpp
        impl/storage/Policies.hpp
        impl/iterator/CodePointIterator.hpp
        impl/tables/unicode_tables/UnicodeData.hpp
)

# Unicode 重表(M6): 单 TU 冷数据。OBJECT 库: 目标文件由伞形目标 Infra(共享库)
# 整体打包, 不再独立归档(链接 InfraString 的消费者若使用重表路径, 实现来自
# Infra 动态库, 无需再单独链接本目标)。
add_library(InfraStringUnicode OBJECT
        impl/tables/unicode_tables/UnicodeDataTables.cpp
)

target_include_directories(InfraString INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraString INTERFACE cxx_std_23)
target_link_libraries(InfraString INTERFACE InfraCommon InfraMath)

target_include_directories(InfraStringUnicode PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraStringUnicode PUBLIC cxx_std_23)
target_link_libraries(InfraStringUnicode PUBLIC InfraCommon)

target_link_libraries(InfraString INTERFACE InfraStringUnicode)
