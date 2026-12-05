//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_UNICODEDATA_HPP
#define PICTOR_INFRA_UNICODEDATA_HPP

/**
 * @file UnicodeData.hpp
 * @brief Unicode 重表访问器(pictor::infra::unicode::unicode_data)——生成文件, 勿手改。
 *
 * 数据源: Unicode 15.1.0 UCD(UnicodeData.txt / CaseFolding.txt /
 * SpecialCasing.txt / DerivedCoreProperties.txt / CompositionExclusions.txt),
 * 由 unicode_tables/generate_tables.py 生成。表数据位于 UnicodeDataTables.cpp
 * (单 TU 冷数据, 经 InfraStringUnicode 静态库编译一次, 链接期可裁剪)。
 * 查找均为二分/线性搜索, 无分配, 实时路径可用。
 */

#include <cstddef>
#include <cstdint>

namespace pictor::infra {
namespace unicode {
namespace impl {

/** @brief 数据所基于的 Unicode 版本 */
constexpr char UnicodeVersion[] = "15.1.0";

struct UcdRange {
    std::uint32_t First;
    std::uint32_t Last;
};

enum class EGeneralCategory : std::uint8_t {
    Unassigned, Lu, Ll, Lt, Lm, Lo, Mn, Mc, Me, Nd, Nl, No, Zs, Zl, Zp, Cc, Cf, Cs, Co,
    Pc, Pd, Ps, Pe, Pi, Pf, Po, Sm, Sc, Sk, So
};

enum class ESpecialCondition : std::uint8_t {
    None, FinalSigma, AfterSoftDotted, MoreAbove, NotBeforeDot
};

struct SpecialCaseEntry {
    std::uint32_t CodePoint;
    char32_t Lower[3];
    char32_t Title[3];
    char32_t Upper[3];
    std::uint8_t LowerCount;
    std::uint8_t TitleCount;
    std::uint8_t UpperCount;
    ESpecialCondition Condition;
};

EGeneralCategory generalCategoryOf(char32_t CodePoint) noexcept;
std::uint8_t combiningClassOf(char32_t CodePoint) noexcept;
char32_t simpleUpperCaseOf(char32_t CodePoint) noexcept;
char32_t simpleLowerCaseOf(char32_t CodePoint) noexcept;
char32_t simpleTitleCaseOf(char32_t CodePoint) noexcept;
const char32_t *decompositionOf(char32_t CodePoint, std::uint32_t *OutCount,
                                bool *OutCompatibility) noexcept;
const char32_t *caseFoldOf(char32_t CodePoint, std::uint32_t *OutCount) noexcept;
char32_t composePair(char32_t First, char32_t Second) noexcept;
bool isXidStart(char32_t CodePoint) noexcept;
bool isXidContinue(char32_t CodePoint) noexcept;
bool isOtherUppercase(char32_t CodePoint) noexcept;
bool isOtherLowercase(char32_t CodePoint) noexcept;
bool isAssigned(char32_t CodePoint) noexcept;
const SpecialCaseEntry *specialCaseEntries() noexcept;
std::size_t specialCaseEntryCount() noexcept;

} // namespace impl
} // namespace unicode
} // namespace pictor::infra

#endif //PICTOR_INFRA_UNICODEDATA_HPP
