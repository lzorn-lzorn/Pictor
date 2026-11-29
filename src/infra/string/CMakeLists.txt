# string — string library:
#   String.hpp is the single public entry (U8String/U16String/U32String aliases,
#   literals, and the full API map); all implementation headers live in detail/.
#   BasicString (24B tri-state owning string: SSO / unique heap / COW heap)
#   StringView / CodePointIterator (non-owning views, honest iterator categories)
#   StringAlgo (Python-aligned algorithms + concatenate, zero implicit allocation)
#   FixedString (compile-time fixed capacity, constexpr friendly)
#   InternTable / InternedString (global interning, index comparison)
#   Unicode / Transcode (UTF-8/16/32 codecs, validation, detection)
#   Hashing / Parse (FNV-1a, transparent hash, number parse/format)
#   Classify / CaseMap / Normalize (Unicode heavy tables, M6)
# depends on common (VersionCompatibility); C++11 compatible with C++20 upgrades.
add_library(InfraString INTERFACE
        String.hpp
        detail/UtfEncoding.md
        detail/Policies.hpp
        detail/Allocator.hpp
        detail/Unicode.hpp
        detail/CodePointIterator.hpp
        detail/StringView.hpp
        detail/BasicString.hpp
        detail/FixedString.hpp
        detail/StringAlgo.hpp
        detail/Hashing.hpp
        detail/Transcode.hpp
        detail/InternedString.hpp
        detail/InternTable.hpp
        detail/Parse.hpp
        detail/Classify.hpp
        detail/CaseMap.hpp
        detail/Normalize.hpp
        detail/unicode_tables/UnicodeData.hpp
)

# Unicode 重表(M6): 单 TU 冷数据, 编译为静态库。
# 需要裁剪二进制体积的使用方可选择不链接本库(此时 Classify/CaseMap/Normalize
# 的重表路径不可用; 核心字符串模块不受影响)。
add_library(InfraStringUnicode STATIC
        detail/unicode_tables/UnicodeDataTables.cpp
)

target_include_directories(InfraString INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraString INTERFACE cxx_std_11)
target_link_libraries(InfraString INTERFACE InfraCommon)

target_include_directories(InfraStringUnicode PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraStringUnicode PUBLIC cxx_std_11)
target_link_libraries(InfraStringUnicode PUBLIC InfraCommon)

target_link_libraries(InfraString INTERFACE InfraStringUnicode)
