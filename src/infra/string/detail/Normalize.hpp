//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_NORMALIZE_HPP
#define PICTOR_INFRA_NORMALIZE_HPP

/**
 * @file Normalize.hpp
 * @brief Unicode 规范化(infra::unicode): NFC / NFD / NFKC / NFKD(UAX #15)。
 *
 * 算法: 递归分解(含 Hangul 音节算法分解) → 规范排序(按组合类稳定排序)
 *       → 规范重组(码点对表 + Hangul 算法 + 组合排除集)。
 * ASCII 快路径: 纯 ASCII 内容在任何规范化形式下不变, 直接拷贝零解码。
 * 数据: unicode_data 重表(见 unicode_tables/), 单 TU 冷数据。
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/StringView.hpp>
#include <infra/string/detail/Unicode.hpp>
#include <infra/string/detail/unicode_tables/UnicodeData.hpp>

namespace infra{
namespace unicode{
/** @brief 规范化形式 */
enum class ENormalizeForm {
    Nfc,  // 规范分解 + 规范重组
    Nfd,  // 规范分解
    Nfkc, // 兼容分解 + 规范重组
    Nfkd  // 兼容分解
};

namespace normalize_detail{
// Hangul 音节参数(UAX #15)
constexpr char32_t HangulSBase       = 0xAC00;
constexpr char32_t HangulLBase       = 0x1100;
constexpr char32_t HangulVBase       = 0x1161;
constexpr char32_t HangulTBase       = 0x11A7;
constexpr std::uint32_t HangulLCount = 19;
constexpr std::uint32_t HangulVCount = 21;
constexpr std::uint32_t HangulTCount = 28;
constexpr std::uint32_t HangulNCount = HangulVCount * HangulTCount; // 588
constexpr std::uint32_t HangulSCount = HangulLCount * HangulNCount; // 11172

inline bool isHangulSyllable(char32_t CodePoint) noexcept {
    return CodePoint >= HangulSBase && CodePoint < HangulSBase + HangulSCount;
}

/** @brief Hangul 音节 → L/V/T 字母(算法分解) */
inline void decomposeHangul(char32_t Syllable, char32_t Out[3], std::uint32_t *OutCount) noexcept {
    const std::uint32_t SIndex = Syllable - HangulSBase;
    Out[0]                     = HangulLBase + SIndex / HangulNCount;
    Out[1]                     = HangulVBase + (SIndex % HangulNCount) / HangulTCount;
    *OutCount                  = 2;
    const std::uint32_t TIndex = SIndex % HangulTCount;
    if (TIndex != 0) {
        Out[2]    = HangulTBase + TIndex;
        *OutCount = 3;
    }
}

/** @brief Hangul 字母 → 音节(算法组合); 不可组合返回 0 */
inline char32_t composeHangul(char32_t First, char32_t Second) noexcept {
    if (First >= HangulLBase && First < HangulLBase + HangulLCount && Second >= HangulVBase &&
        Second < HangulVBase + HangulVCount) {
        return HangulSBase +
               ((First - HangulLBase) * HangulVCount + (Second - HangulVBase)) * HangulTCount;
    }
    if (First >= HangulSBase && First < HangulSBase + HangulSCount &&
        (First - HangulSBase) % HangulTCount == 0 && Second >= HangulTBase &&
        Second < HangulTBase + HangulTCount) {
        return First + (Second - HangulTBase);
    }
    return 0;
}

/**
 * @brief 递归分解(显式栈, 防深递归)
 * @param CodePoint 待分解码点
 * @param Compatible 是否应用兼容分解(NFKC/NFKD)
 * @param Out 输出缓冲(追加式)
 */
inline void decompose(char32_t CodePoint, bool Compatible, std::vector<char32_t> *Out) {
    std::vector<char32_t> Stack;
    Stack.push_back(CodePoint);
    while (!Stack.empty()) {
        const char32_t Current = Stack.back();
        Stack.pop_back();
        if (isHangulSyllable(Current)) {
            char32_t HangulParts[3];
            std::uint32_t Count = 0;
            decomposeHangul(Current, HangulParts, &Count);
            for (std::uint32_t I = Count; I-- > 0;) {
                Stack.push_back(HangulParts[I]);
            }
            continue;
        }
        std::uint32_t Count     = 0;
        bool IsCompat           = false;
        const char32_t *Mapping =
            unicode_data::decompositionOf(Current, &Count, &IsCompat);
        if (Mapping && (Compatible || !IsCompat)) {
            for (std::uint32_t I = Count; I-- > 0;) {
                Stack.push_back(Mapping[I]);
            }
            continue;
        }
        Out->push_back(Current);
    }
}

/** @brief 规范排序: 非起始组合标记按组合类稳定排序(UAX #15 3.11) */
inline void canonicalOrder(std::vector<char32_t> *Buffer) noexcept {
    for (std::size_t I = 1; I < Buffer->size(); ++I) {
        const std::uint8_t Class = unicode_data::combiningClassOf((*Buffer)[I]);
        if (Class == 0) {
            continue;
        }
        std::size_t J = I;
        while (J > 0) {
            const std::uint8_t PrevClass = unicode_data::combiningClassOf((*Buffer)[J - 1]);
            if (PrevClass == 0 || PrevClass <= Class) {
                break; // 起始字符阻挡, 或已有序(稳定)
            }
            std::swap((*Buffer)[J - 1], (*Buffer)[J]);
            --J;
        }
    }
}

/** @brief 规范重组: 起始字符 + 未被阻挡的组合标记(UAX #15 3.12) */
inline void compose(std::vector<char32_t> *Buffer) noexcept {
    if (Buffer->size() < 2) {
        return;
    }
    std::size_t StarterPos = 0;
    char32_t StarterCh     = (*Buffer)[0];
    std::uint8_t LastClass = unicode_data::combiningClassOf(StarterCh);
    for (std::size_t I = 1; I < Buffer->size(); ++I) {
        const char32_t Current   = (*Buffer)[I];
        const std::uint8_t Class = unicode_data::combiningClassOf(Current);
        if (LastClass == 0 || LastClass < Class) {
            char32_t Composed = unicode_data::composePair(StarterCh, Current);
            if (Composed == 0) {
                Composed = composeHangul(StarterCh, Current);
            }
            if (Composed != 0) {
                (*Buffer)[StarterPos] = Composed;
                StarterCh             = Composed;
                Buffer->erase(Buffer->begin() + static_cast<std::ptrdiff_t>(I));
                LastClass = 0; // 组合结果组合类恒 0
                --I;           // 原地继续检查新码点
                continue;
            }
        }
        if (Class == 0) {
            StarterPos = I;
            StarterCh  = Current;
        }
        LastClass = Class;
    }
}
} // namespace normalize_detail

/**
 * @brief Unicode 规范化
 * @param View 输入视图(合法编码, 库内部不变量)
 * @param Form 规范化形式
 * @return 规范化结果(拥有; 纯 ASCII 输入直接拷贝)
 */
template<typename CharType>
inline BasicString<CharType> normalize(BasicStringView<CharType> View, ENormalizeForm Form) {
    // ASCII 快路径: ASCII 内容在任何规范化形式下不变
    if (View.isAscii()) {
        return BasicString<CharType>(View);
    }
    const bool Compatible = Form == ENormalizeForm::Nfkc || Form == ENormalizeForm::Nfkd;
    const bool DoCompose  = Form == ENormalizeForm::Nfc || Form == ENormalizeForm::Nfkc;

    std::vector<char32_t> Buffer;
    Buffer.reserve(View.size());
    const CharType *End = View.data() + View.size();
    const CharType *P   = View.data();
    while (P != End) {
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(P, nullptr);
        normalize_detail::decompose(CodePoint, Compatible, &Buffer);
        P = unicode::Advance<CharType>::next(P, End);
    }
    normalize_detail::canonicalOrder(&Buffer);
    if (DoCompose) {
        normalize_detail::compose(&Buffer);
    }
    // 精确容量后编码回 CharType
    std::size_t UnitTotal = 0;
    for (const char32_t CodePoint : Buffer) {
        CharType EncodeBuffer[4];
        UnitTotal += unicode::Encoder<CharType>::encode(CodePoint, EncodeBuffer);
    }
    BasicString<CharType> Result;
    Result.reserve(UnitTotal);
    for (const char32_t CodePoint : Buffer) {
        CharType EncodeBuffer[4];
        const std::uint32_t Units = unicode::Encoder<CharType>::encode(CodePoint, EncodeBuffer);
        Result.append(EncodeBuffer, Units);
    }
    return Result;
}

/** @brief NFC 规范化(规范分解 + 重组) */
template<typename CharType>
inline BasicString<CharType> normalizeNfc(BasicStringView<CharType> View) {
    return normalize(View, ENormalizeForm::Nfc);
}

/** @brief NFD 规范化(规范分解) */
template<typename CharType>
inline BasicString<CharType> normalizeNfd(BasicStringView<CharType> View) {
    return normalize(View, ENormalizeForm::Nfd);
}

/** @brief NFKC 规范化(兼容分解 + 重组) */
template<typename CharType>
inline BasicString<CharType> normalizeNfkc(BasicStringView<CharType> View) {
    return normalize(View, ENormalizeForm::Nfkc);
}

/** @brief NFKD 规范化(兼容分解) */
template<typename CharType>
inline BasicString<CharType> normalizeNfkd(BasicStringView<CharType> View) {
    return normalize(View, ENormalizeForm::Nfkd);
}
} // namespace unicode
} // namespace infra

#endif //PICTOR_INFRA_NORMALIZE_HPP
