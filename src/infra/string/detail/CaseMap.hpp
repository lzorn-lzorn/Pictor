//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_CASEMAP_HPP
#define PICTOR_INFRA_CASEMAP_HPP

/**
 * @file CaseMap.hpp
 * @brief Unicode 大小写映射(infra::unicode): 对标 Python str.lower/upper/title/
 * capitalize/swapcase/casefold。
 *
 * - 简单映射 + SpecialCasing 上下文规则(希腊末位 sigma、立陶宛软点规则);
 * - 完整折叠(casefold)使用 CaseFolding.txt 的 C+F 状态, 支持多码点展开(ß → ss);
 * - 字符串级提供 ASCII 快路径(纯 ASCII 内容字节级转换, 不触碰重表);
 * - 默认区域(非土耳其/立陶宛区域)的通用规则; 区域专用无条件规则不采用。
 */

#include <cstdint>
#include <vector>

#include <infra/common/VersionCompatibility.hpp>
#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/Classify.hpp>
#include <infra/string/detail/StringView.hpp>
#include <infra/string/detail/Unicode.hpp>
#include <infra/string/detail/unicode_tables/UnicodeData.hpp>

namespace infra{
namespace unicode{
// ---------------------------------------------------------------------------
// 码点级简单映射(无上下文; 无映射返回码点自身)
// ---------------------------------------------------------------------------

/** @return 大写映射(简单); 无映射返回自身 */
inline char32_t toUpperCaseOf(char32_t CodePoint) noexcept {
    const char32_t Mapped = unicode_data::simpleUpperCaseOf(CodePoint);
    return Mapped != 0 ? Mapped : CodePoint;
}

/** @return 小写映射(简单); 无映射返回自身 */
inline char32_t toLowerCaseOf(char32_t CodePoint) noexcept {
    const char32_t Mapped = unicode_data::simpleLowerCaseOf(CodePoint);
    return Mapped != 0 ? Mapped : CodePoint;
}

/** @return 标题映射(简单); 无映射返回自身 */
inline char32_t toTitleCaseOf(char32_t CodePoint) noexcept {
    const char32_t Mapped = unicode_data::simpleTitleCaseOf(CodePoint);
    return Mapped != 0 ? Mapped : CodePoint;
}

// ---------------------------------------------------------------------------
// 字符串级(完整上下文规则 + ASCII 快路径)
// ---------------------------------------------------------------------------

namespace case_map_detail{
/** @brief 映射字段选择 */
enum class ECaseOperation {
    Lower, // 取 Lower 映射
    Title, // 取 Title 映射
    Upper  // 取 Upper 映射
};

// 软点字符(i / j / i-ogonek; 立陶宛规则上下文)
inline bool isSoftDotted(char32_t CodePoint) noexcept {
    return CodePoint == 0x0069 || CodePoint == 0x006A || CodePoint == 0x012F;
}

/**
 * @brief 特殊大小写条件判定(UAX SpecialCasing)
 * @param Condition 条件类型
 * @param Cps 码点序列
 * @param I 当前码点下标
 */
inline bool specialConditionMatches(unicode_data::ESpecialCondition Condition,
                                    const std::vector<char32_t> &Cps,
                                    std::size_t I) noexcept {
    switch (Condition) {
        case unicode_data::ESpecialCondition::FinalSigma:
            // 希腊末位 sigma: 前为 cased 且后非 cased(含串尾)
            return I > 0 && unicode::isCased(Cps[I - 1]) &&
                   (I + 1 >= Cps.size() || !unicode::isCased(Cps[I + 1]));
        case unicode_data::ESpecialCondition::AfterSoftDotted:
            // 软点之后(组合点上加点号吸收为无)
            return I > 0 && isSoftDotted(Cps[I - 1]);
        case unicode_data::ESpecialCondition::MoreAbove:
            // 后随组合类 230 的标记
            return I + 1 < Cps.size() && unicode_data::combiningClassOf(Cps[I + 1]) == 230;
        case unicode_data::ESpecialCondition::NotBeforeDot:
            // 后非组合点号
            return !(I + 1 < Cps.size() && Cps[I + 1] == 0x0307);
        case unicode_data::ESpecialCondition::None:
        default:
            return true;
    }
}

/** @brief 取特殊规则条目的指定映射 */
inline const char32_t *entryMappingOf(const unicode_data::SpecialCaseEntry &Entry,
                                      ECaseOperation Op,
                                      std::uint32_t *OutCount) noexcept {
    switch (Op) {
        case ECaseOperation::Lower:
            *OutCount = Entry.LowerCount;
            return Entry.Lower;
        case ECaseOperation::Title:
            *OutCount = Entry.TitleCount;
            return Entry.Title;
        case ECaseOperation::Upper:
        default:
            *OutCount = Entry.UpperCount;
            return Entry.Upper;
    }
}

/**
 * @brief 完整映射查找(简单映射 + 特殊规则按上下文覆盖)
 * @param CodePoint 待映射码点
 * @param Op 映射操作
 * @param Cps 上下文码点序列
 * @param I 当前下标
 * @param OutCount 出参: 映射长度(0 = 删除该码点)
 * @param SelfBuffer 单码点兜底缓冲(返回指针时保证其生命周期覆盖使用)
 * @return 映射序列(表内或 SelfBuffer)
 */
inline const char32_t *mappingOf(char32_t CodePoint,
                                 ECaseOperation Op,
                                 const std::vector<char32_t> &Cps,
                                 std::size_t I,
                                 std::uint32_t *OutCount,
                                 char32_t *SelfBuffer) noexcept {
    char32_t Simple = 0;
    switch (Op) {
        case ECaseOperation::Lower:
            Simple = unicode_data::simpleLowerCaseOf(CodePoint);
            break;
        case ECaseOperation::Title:
            Simple = unicode_data::simpleTitleCaseOf(CodePoint);
            break;
        case ECaseOperation::Upper:
        default:
            Simple = unicode_data::simpleUpperCaseOf(CodePoint);
            break;
    }
    const unicode_data::SpecialCaseEntry *Unconditional = nullptr;
    const unicode_data::SpecialCaseEntry *Entries       = unicode_data::specialCaseEntries();
    const std::size_t Count                             = unicode_data::specialCaseEntryCount();
    for (std::size_t K = 0; K < Count; ++K) {
        if (Entries[K].CodePoint != CodePoint) {
            continue;
        }
        if (Entries[K].Condition == unicode_data::ESpecialCondition::None) {
            Unconditional = &Entries[K];
            continue;
        }
        if (specialConditionMatches(Entries[K].Condition, Cps, I)) {
            return entryMappingOf(Entries[K], Op, OutCount);
        }
    }
    if (Unconditional) {
        return entryMappingOf(*Unconditional, Op, OutCount);
    }
    SelfBuffer[0] = Simple != 0 ? Simple : CodePoint;
    *OutCount     = 1;
    return SelfBuffer;
}

/** @brief 码点序列编码回 CharType 字符串(精确容量) */
template<typename CharType>
inline BasicString<CharType> encodeResult(const std::vector<char32_t> &CodePoints) {
    std::size_t UnitTotal = 0;
    for (char32_t CodePoint : CodePoints) {
        CharType EncodeBuffer[4];
        UnitTotal += unicode::Encoder<CharType>::encode(CodePoint, EncodeBuffer);
    }
    BasicString<CharType> Result;
    Result.reserve(UnitTotal);
    for (char32_t CodePoint : CodePoints) {
        CharType EncodeBuffer[4];
        const std::uint32_t Units = unicode::Encoder<CharType>::encode(CodePoint, EncodeBuffer);
        Result.append(EncodeBuffer, Units);
    }
    return Result;
}

/** @brief 逐码点应用同一操作的通用变换(含上下文) */
template<typename CharType>
inline BasicString<CharType> transform(BasicStringView<CharType> View, ECaseOperation Op) {
    if (View.isEmpty()) {
        return BasicString<CharType>();
    }
    // ASCII 快路径: 字节级转换
    if (View.isAscii()) {
        BasicString<CharType> Result(View);
        CharType *P = Result.data();
        for (std::size_t I = 0; I < Result.size(); ++I) {
            const auto Unit = static_cast<char32_t>(static_cast<typename std::make_unsigned<CharType>::type>(P[I]));
            char32_t Mapped = Unit;
            if (Op == ECaseOperation::Lower) {
                Mapped = Unit >= 'A' && Unit <= 'Z' ? Unit + 32 : Unit;
            }
            else if (Op == ECaseOperation::Upper) {
                Mapped = Unit >= 'a' && Unit <= 'z' ? Unit - 32 : Unit;
            }
            P[I] = static_cast<CharType>(Mapped);
        }
        return Result;
    }
    std::vector<char32_t> Cps;
    Cps.reserve(View.size());
    const CharType *End = View.data() + View.size();
    for (const CharType *P = View.data(); P != End;) {
        Cps.push_back(unicode::Decoder<CharType>::decode(P, nullptr));
        P = unicode::Advance<CharType>::next(P, End);
    }
    std::vector<char32_t> Out;
    Out.reserve(Cps.size() + Cps.size() / 4);
    for (std::size_t I = 0; I < Cps.size(); ++I) {
        std::uint32_t Count     = 0;
        char32_t SelfBuffer[1]  = {0};
        const char32_t *Mapping = mappingOf(Cps[I], Op, Cps, I, &Count, SelfBuffer);
        for (std::uint32_t K = 0; K < Count; ++K) {
            Out.push_back(Mapping[K]);
        }
    }
    return encodeResult<CharType>(Out);
}
} // namespace case_map_detail

/**
 * @brief 转大写(完整上下文规则)
 * @param View 输入视图
 * @return 映射结果(拥有)
 */
template<typename CharType>
inline BasicString<CharType> toUpper(BasicStringView<CharType> View) {
    return case_map_detail::transform(View, case_map_detail::ECaseOperation::Upper);
}

/**
 * @brief 转小写(完整上下文规则, 含希腊末位 sigma 与立陶宛规则)
 * @param View 输入视图
 */
template<typename CharType>
inline BasicString<CharType> toLower(BasicStringView<CharType> View) {
    return case_map_detail::transform(View, case_map_detail::ECaseOperation::Lower);
}

/**
 * @brief 完整折叠(Python str.casefold 语义: CaseFolding C+F, 支持多码点展开)
 * @param View 输入视图
 * @note 折叠无上下文规则; ASCII 内容恒等
 */
template<typename CharType>
inline BasicString<CharType> toCasefold(BasicStringView<CharType> View) {
    if (View.isEmpty()) {
        return BasicString<CharType>();
    }
    // ASCII 快路径: 折叠 = 小写化(其余 ASCII 不变)
    if (View.isAscii()) {
        BasicString<CharType> Result(View);
        CharType *P = Result.data();
        for (std::size_t I = 0; I < Result.size(); ++I) {
            const char32_t Unit = static_cast<char32_t>(
                static_cast<typename std::make_unsigned<CharType>::type>(P[I]));
            if (Unit >= 'A' && Unit <= 'Z') {
                P[I] = static_cast<CharType>(Unit + 32);
            }
        }
        return Result;
    }
    std::vector<char32_t> Out;
    Out.reserve(View.size());
    const CharType *End = View.data() + View.size();
    for (const CharType *P = View.data(); P != End;) {
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(P, nullptr);
        std::uint32_t Count      = 0;
        if (const char32_t *Mapping  = unicode_data::caseFoldOf(CodePoint, &Count)) {
            for (std::uint32_t K = 0; K < Count; ++K) {
                Out.push_back(Mapping[K]);
            }
        }
        else {
            Out.push_back(CodePoint);
        }
        P = unicode::Advance<CharType>::next(P, End);
    }
    return case_map_detail::encodeResult<CharType>(Out);
}

/**
 * @brief 大小写互换(Python str.swapcase: 大写→小写, 小写→大写, 其余不变)
 * @param View 输入视图
 */
template<typename CharType>
inline BasicString<CharType> toSwapCase(BasicStringView<CharType> View) {
    if (View.isEmpty()) {
        return BasicString<CharType>();
    }
    if (View.isAscii()) {
        BasicString<CharType> Result(View);
        CharType *P = Result.data();
        for (std::size_t I = 0; I < Result.size(); ++I) {
            const auto Unit = static_cast<char32_t>(static_cast<typename std::make_unsigned<CharType>::type>(P[I]));
            char32_t Mapped = Unit;
            if (Unit >= 'A' && Unit <= 'Z') {
                Mapped = Unit + 32;
            }
            else if (Unit >= 'a' && Unit <= 'z') {
                Mapped = Unit - 32;
            }
            P[I] = static_cast<CharType>(Mapped);
        }
        return Result;
    }
    std::vector<char32_t> Cps;
    Cps.reserve(View.size());
    const CharType *End = View.data() + View.size();
    for (const CharType *P = View.data(); P != End;) {
        Cps.push_back(unicode::Decoder<CharType>::decode(P, nullptr));
        P = unicode::Advance<CharType>::next(P, End);
    }
    std::vector<char32_t> Out;
    Out.reserve(Cps.size());
    for (std::size_t I = 0; I < Cps.size(); ++I) {
        std::uint32_t Count     = 0;
        char32_t SelfBuffer[1]  = {0};
        const char32_t *Mapping = nullptr;
        if (unicode::isUpper(Cps[I])) {
            Mapping = case_map_detail::mappingOf(Cps[I],
                                                 case_map_detail::ECaseOperation::Lower,
                                                 Cps,
                                                 I,
                                                 &Count,
                                                 SelfBuffer);
        }
        else if (unicode::isLower(Cps[I])) {
            Mapping = case_map_detail::mappingOf(Cps[I],
                                                 case_map_detail::ECaseOperation::Upper,
                                                 Cps,
                                                 I,
                                                 &Count,
                                                 SelfBuffer);
        }
        else {
            SelfBuffer[0] = Cps[I];
            Count         = 1;
            Mapping       = SelfBuffer;
        }
        for (std::uint32_t K = 0; K < Count; ++K) {
            Out.push_back(Mapping[K]);
        }
    }
    return case_map_detail::encodeResult<CharType>(Out);
}

/**
 * @brief 词首大写(Python str.title: 每个词首 cased 字符转标题, 其余 cased 转小写)
 * @param View 输入视图
 */
template<typename CharType>
inline BasicString<CharType> toTitle(BasicStringView<CharType> View) {
    if (View.isEmpty()) {
        return BasicString<CharType>();
    }
    if (View.isAscii()) {
        BasicString<CharType> Result(View);
        CharType *P    = Result.data();
        bool PrevCased = false;
        for (std::size_t I = 0; I < Result.size(); ++I) {
            const auto Unit = static_cast<char32_t>(static_cast<typename std::make_unsigned<CharType>::type>(P[I]));
            const bool Cased = (Unit >= 'A' && Unit <= 'Z') || (Unit >= 'a' && Unit <= 'z');
            char32_t Mapped  = Unit;
            if (Cased) {
                if (!PrevCased && Unit >= 'a' && Unit <= 'z') {
                    Mapped = Unit - 32; // 词首转大写
                }
                else if (PrevCased && Unit >= 'A' && Unit <= 'Z') {
                    Mapped = Unit + 32; // 词中转小写
                }
            }
            P[I]      = static_cast<CharType>(Mapped);
            PrevCased = Cased;
        }
        return Result;
    }
    std::vector<char32_t> Cps;
    Cps.reserve(View.size());
    const CharType *End = View.data() + View.size();
    for (const CharType *P = View.data(); P != End;) {
        Cps.push_back(unicode::Decoder<CharType>::decode(P, nullptr));
        P = unicode::Advance<CharType>::next(P, End);
    }
    std::vector<char32_t> Out;
    Out.reserve(Cps.size());
    for (std::size_t I = 0; I < Cps.size(); ++I) {
        if (!unicode::isCased(Cps[I])) {
            Out.push_back(Cps[I]);
            continue;
        }
        const bool PrevCased                     = I > 0 && unicode::isCased(Cps[I - 1]);
        const case_map_detail::ECaseOperation Op =
            PrevCased
                ? case_map_detail::ECaseOperation::Lower
                : case_map_detail::ECaseOperation::Title;
        std::uint32_t Count     = 0;
        char32_t SelfBuffer[1]  = {0};
        const char32_t *Mapping = case_map_detail::mappingOf(Cps[I], Op, Cps, I, &Count, SelfBuffer);
        for (std::uint32_t K = 0; K < Count; ++K) {
            Out.push_back(Mapping[K]);
        }
    }
    return case_map_detail::encodeResult<CharType>(Out);
}

/**
 * @brief 首字符大写(Python str.capitalize: 首字符转标题, 其余转小写)
 * @param View 输入视图
 */
template<typename CharType>
inline BasicString<CharType> toCapitalize(BasicStringView<CharType> View) {
    if (View.isEmpty()) {
        return BasicString<CharType>();
    }
    if (View.isAscii()) {
        BasicString<CharType> Result(View);
        CharType *P = Result.data();
        for (std::size_t I = 0; I < Result.size(); ++I) {
            const auto Unit = static_cast<char32_t>(static_cast<typename std::make_unsigned<CharType>::type>(P[I]));
            char32_t Mapped = Unit;
            if (I == 0 && Unit >= 'a' && Unit <= 'z') {
                Mapped = Unit - 32;
            }
            else if (I > 0 && Unit >= 'A' && Unit <= 'Z') {
                Mapped = Unit + 32;
            }
            P[I] = static_cast<CharType>(Mapped);
        }
        return Result;
    }
    std::vector<char32_t> Cps;
    Cps.reserve(View.size());
    const CharType *End = View.data() + View.size();
    for (const CharType *P = View.data(); P != End;) {
        Cps.push_back(unicode::Decoder<CharType>::decode(P, nullptr));
        P = unicode::Advance<CharType>::next(P, End);
    }
    std::vector<char32_t> Out;
    Out.reserve(Cps.size());
    for (std::size_t I = 0; I < Cps.size(); ++I) {
        const case_map_detail::ECaseOperation Op =
            I == 0
                ? case_map_detail::ECaseOperation::Title
                : case_map_detail::ECaseOperation::Lower;
        std::uint32_t Count     = 0;
        char32_t SelfBuffer[1]  = {0};
        const char32_t *Mapping = case_map_detail::mappingOf(Cps[I], Op, Cps, I, &Count, SelfBuffer);
        for (std::uint32_t K = 0; K < Count; ++K) {
            Out.push_back(Mapping[K]);
        }
    }
    return case_map_detail::encodeResult<CharType>(Out);
}
} // namespace unicode
} // namespace infra

#endif //PICTOR_INFRA_CASEMAP_HPP
