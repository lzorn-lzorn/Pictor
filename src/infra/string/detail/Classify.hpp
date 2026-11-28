//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_CLASSIFY_HPP
#define PICTOR_INFRA_CLASSIFY_HPP

/**
 * @file Classify.hpp
 * @brief Unicode 字符分类(infra::unicode): 对标 Python str.is* 系列。
 *
 * - 表驱动(unicode_data 重表, 见 unicode_tables/), 码点级谓词 + 字符串级谓词;
 * - 字符串级全部提供 ASCII 快路径(纯 ASCII 内容不触碰重表);
 * - 空串对全部 is* 谓词返回 false(与 Python 一致);
 * - isIdentifier 附 Python 的 NFKC 自等校验(O(n), 依赖 Normalize 模块);
 * - isTitle 为算法判定(词首大写/标题, 词中小写), 无表。
 */

#include <cstdint>

#include <infra/common/VersionCompatibility.hpp>
#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/Normalize.hpp>
#include <infra/string/detail/StringView.hpp>
#include <infra/string/detail/Unicode.hpp>
#include <infra/string/detail/unicode_tables/UnicodeData.hpp>

namespace infra{
namespace unicode{
// ---------------------------------------------------------------------------
// 码点级谓词
// ---------------------------------------------------------------------------

/** @brief 字母(Lu/Ll/Lt/Lm/Lo) */
inline bool isAlpha(char32_t CodePoint) noexcept {
    switch (unicode_data::generalCategoryOf(CodePoint)) {
        case unicode_data::EGeneralCategory::Lu:
        case unicode_data::EGeneralCategory::Ll:
        case unicode_data::EGeneralCategory::Lt:
        case unicode_data::EGeneralCategory::Lm:
        case unicode_data::EGeneralCategory::Lo:
            return true;
        default:
            return false;
    }
}

/** @brief 十进制数字(Nd) */
inline bool isDigit(char32_t CodePoint) noexcept {
    return unicode_data::generalCategoryOf(CodePoint) == unicode_data::EGeneralCategory::Nd;
}

/** @brief 十进制数字(Nd; 与 isDigit 同义) */
inline bool isDecimal(char32_t CodePoint) noexcept {
    return isDigit(CodePoint);
}

/** @brief 数值字符(Nd/Nl/No) */
inline bool isNumeric(char32_t CodePoint) noexcept {
    switch (unicode_data::generalCategoryOf(CodePoint)) {
        case unicode_data::EGeneralCategory::Nd:
        case unicode_data::EGeneralCategory::Nl:
        case unicode_data::EGeneralCategory::No:
            return true;
        default:
            return false;
    }
}

/** @brief 字母或数字 */
inline bool isAlnum(char32_t CodePoint) noexcept {
    return isAlpha(CodePoint) || isNumeric(CodePoint);
}

/** @brief 空白(与 Python str.isspace 集合一致, 即 unicode::isWhitespace) */
inline bool isSpace(char32_t CodePoint) noexcept {
    return unicode::isWhitespace(CodePoint);
}

/** @brief 大写(Lu + Other_Uppercase) */
inline bool isUpper(char32_t CodePoint) noexcept {
    return unicode_data::generalCategoryOf(CodePoint) == unicode_data::EGeneralCategory::Lu ||
           unicode_data::isOtherUppercase(CodePoint);
}

/** @brief 小写(Ll + Other_Lowercase) */
inline bool isLower(char32_t CodePoint) noexcept {
    return unicode_data::generalCategoryOf(CodePoint) == unicode_data::EGeneralCategory::Ll ||
           unicode_data::isOtherLowercase(CodePoint);
}

/** @brief 标题大小写(Lt) */
inline bool isTitleCase(char32_t CodePoint) noexcept {
    return unicode_data::generalCategoryOf(CodePoint) == unicode_data::EGeneralCategory::Lt;
}

/** @brief 有大小写概念的字符(Lu/Ll/Lt) */
inline bool isCased(char32_t CodePoint) noexcept {
    switch (unicode_data::generalCategoryOf(CodePoint)) {
        case unicode_data::EGeneralCategory::Lu:
        case unicode_data::EGeneralCategory::Ll:
        case unicode_data::EGeneralCategory::Lt:
            return true;
        default:
            return false;
    }
}

/** @brief 可打印字符(已分配且非 Cc/Cf/Cs/Co/Zl/Zp) */
inline bool isPrintable(char32_t CodePoint) noexcept {
    if (!unicode_data::isAssigned(CodePoint)) {
        return false;
    }
    switch (unicode_data::generalCategoryOf(CodePoint)) {
        case unicode_data::EGeneralCategory::Cc:
        case unicode_data::EGeneralCategory::Cf:
        case unicode_data::EGeneralCategory::Cs:
        case unicode_data::EGeneralCategory::Co:
        case unicode_data::EGeneralCategory::Zl:
        case unicode_data::EGeneralCategory::Zp:
            return false;
        default:
            return true;
    }
}

/** @brief 标识符首字符('_' 或 XID_Start) */
inline bool isIdentifierStart(char32_t CodePoint) noexcept {
    return CodePoint == '_' || unicode_data::isXidStart(CodePoint);
}

/** @brief 标识符后续字符(XID_Continue) */
inline bool isIdentifierContinue(char32_t CodePoint) noexcept {
    return unicode_data::isXidContinue(CodePoint);
}

// ---------------------------------------------------------------------------
// 字符串级谓词(ASCII 快路径)
// ---------------------------------------------------------------------------

namespace classify_detail{
// 纯 ASCII 位表快路径(与 Unicode 表结果对 ASCII 完全一致)
inline bool asciiIsAlpha(char32_t C) noexcept {
    return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z');
}

inline bool asciiIsDigit(char32_t C) noexcept {
    return C >= '0' && C <= '9';
}

inline bool asciiIsNumeric(char32_t C) noexcept {
    return asciiIsDigit(C);
}

inline bool asciiIsAlnum(char32_t C) noexcept {
    return asciiIsAlpha(C) || asciiIsDigit(C);
}

inline bool asciiIsSpace(char32_t C) noexcept {
    return unicode::isWhitespace(C);
}

inline bool asciiIsUpper(char32_t C) noexcept {
    return C >= 'A' && C <= 'Z';
}

inline bool asciiIsLower(char32_t C) noexcept {
    return C >= 'a' && C <= 'z';
}

inline bool asciiIsPrintable(char32_t C) noexcept {
    return C >= 0x20 && C < 0x7F;
}

/**
 * @brief 字符串级"全部满足"判定
 * @tparam CharType 底层字符类型
 * @param View 输入视图
 * @param AsciiPred ASCII 快路径谓词
 * @param UnicodePred 非 ASCII 码点谓词
 * @return 是否每个码点都满足谓词; 空串返回 false(与 Python 一致)
 */
template<typename CharType>
inline bool allOf(BasicStringView<CharType> View,
                  bool (*AsciiPred)(char32_t),
                  bool (*UnicodePred)(char32_t)) noexcept {
    if (View.isEmpty()) {
        return false;
    }
    const CharType *End = View.data() + View.size();
    if (View.isAscii()) {
        for (const CharType *P = View.data(); P != End; ++P) {
            if (!AsciiPred(static_cast<char32_t>(
                               static_cast<typename std::make_unsigned<CharType>::type>(P[0])))) {
                return false;
            }
        }
        return true;
    }
    for (const CharType *P = View.data(); P != End;) {
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(P, nullptr);
        const bool Ok            = CodePoint < 0x80u ? AsciiPred(CodePoint) : UnicodePred(CodePoint);
        if (!Ok) {
            return false;
        }
        P = unicode::Advance<CharType>::next(P, End);
    }
    return true;
}
} // namespace classify_detail

template<typename CharType>
inline bool isAlpha(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsAlpha, isAlpha);
}

template<typename CharType>
inline bool isDigit(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsDigit, isDigit);
}

template<typename CharType>
inline bool isDecimal(BasicStringView<CharType> View) noexcept {
    return isDigit(View);
}

template<typename CharType>
inline bool isNumeric(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsNumeric, isNumeric);
}

template<typename CharType>
inline bool isAlnum(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsAlnum, isAlnum);
}

template<typename CharType>
inline bool isSpace(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsSpace, isSpace);
}

template<typename CharType>
inline bool isUpper(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsUpper, isUpper);
}

template<typename CharType>
inline bool isLower(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsLower, isLower);
}

template<typename CharType>
inline bool isPrintable(BasicStringView<CharType> View) noexcept {
    return classify_detail::allOf(View, classify_detail::asciiIsPrintable, isPrintable);
}

/**
 * @brief 是否合法标识符(Python str.isidentifier 语义)
 * @param View 输入视图
 * @return 非空、首字符 XID_Start、其余 XID_Continue, 且 NFKC 规范化后自等
 * @note NFKC 自等校验走 Normalize 重表路径(O(n)); 不需要该约束时直接组合
 *       isIdentifierStart / isIdentifierContinue
 */
template<typename CharType>
inline bool isIdentifier(BasicStringView<CharType> View) noexcept {
    if (View.isEmpty()) {
        return false;
    }
    const CharType *End  = View.data() + View.size();
    const CharType *P    = View.data();
    const char32_t First = unicode::Decoder<CharType>::decode(P, nullptr);
    if (!isIdentifierStart(First)) {
        return false;
    }
    P = unicode::Advance<CharType>::next(P, End);
    for (; P != End;) {
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(P, nullptr);
        if (!isIdentifierContinue(CodePoint)) {
            return false;
        }
        P = unicode::Advance<CharType>::next(P, End);
    }
    // Python 附加约束: NFKC 规范化后必须自等
    return normalize(View, ENormalizeForm::Nfkc) == View;
}

/**
 * @brief 是否标题大小写风格(Python str.istitle 语义, 算法判定无表)
 * @param View 输入视图
 * @return 至少一个 cased 字符; 词首 cased 字符为大写/标题, 其余 cased 字符为小写
 */
template<typename CharType>
inline bool isTitle(BasicStringView<CharType> View) noexcept {
    bool AnyCased       = false;
    bool PrevCased      = false;
    const CharType *End = View.data() + View.size();
    for (const CharType *P = View.data(); P != End;) {
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(P, nullptr);
        if (isCased(CodePoint)) {
            AnyCased = true;
            if (!PrevCased) {
                if (!isUpper(CodePoint) && !isTitleCase(CodePoint)) {
                    return false;
                }
            }
            else if (!isLower(CodePoint)) {
                return false;
            }
        }
        PrevCased = isCased(CodePoint);
        P         = unicode::Advance<CharType>::next(P, End);
    }
    return AnyCased;
}
} // namespace unicode
} // namespace infra

#endif //PICTOR_INFRA_CLASSIFY_HPP
