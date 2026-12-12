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

#include <infra/string/BasicString.hpp>
#include <infra/string/StringView.hpp>
#include <infra/string/Unicode.hpp>
#include <infra/string/impl/tables/unicode_tables/UnicodeData.hpp>

namespace infra{
namespace unicode{
/** @brief 规范化形式 */
enum class ENormalizeForm {
    Nfc,  // 规范分解 + 规范重组
    Nfd,  // 规范分解
    Nfkc, // 兼容分解 + 规范重组
    Nfkd  // 兼容分解
};

namespace impl{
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
    // 合法尾辅音为 U+11A8..U+11C2(HangulTBase+1 起; HangulTBase=U+11A7 本身
    // 不是尾辅音, 只是索引基准). 旧区间 [TBase, TBase+TCount) 错误包含 U+11A7,
    // 使输入 U+AC00 U+11A7 被错误组合为 U+AC00 并删除第二个码点(NFC 应保留两码点).
    if (First >= HangulSBase && First < HangulSBase + HangulSCount &&
        (First - HangulSBase) % HangulTCount == 0 && Second > HangulTBase &&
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
            impl::decompositionOf(Current, &Count, &IsCompat);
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
    // 按组合段(相邻非零组合类的连续区间, 段界为组合类 0 的起始字符)分别
    // 稳定排序: std::stable_sort 保证同类标记相对顺序不变(与旧插入排序语义
    // 一致), 并把长组合标记序列的最坏复杂度从 O(n²) 降到 O(n log n).
    std::size_t I = 0;
    while (I < Buffer->size()) {
        while (I < Buffer->size() && impl::combiningClassOf((*Buffer)[I]) == 0) {
            ++I;
        }
        if (I >= Buffer->size()) {
            break;
        }
        const std::size_t SegmentBegin = I;
        while (I < Buffer->size() && impl::combiningClassOf((*Buffer)[I]) != 0) {
            ++I;
        }
        std::stable_sort(
            Buffer->begin() + static_cast<std::ptrdiff_t>(SegmentBegin),
            Buffer->begin() + static_cast<std::ptrdiff_t>(I),
            [](char32_t Left, char32_t Right) noexcept {
                return impl::combiningClassOf(Left) < impl::combiningClassOf(Right);
            });
    }
}

/** @brief 规范重组: 起始字符 + 未被阻挡的组合标记(UAX #15 3.12) */
inline void compose(std::vector<char32_t> *Buffer) noexcept {
    if (Buffer->size() < 2) {
        return;
    }
    // 读写下标压实: 被组合掉的标记不写入(Write 不推进), 结束统一 resize ——
    // 消除逐项从 vector 中间 erase 的最坏 O(n²).
    std::size_t Write      = 0;
    std::size_t StarterPos = 0;
    char32_t StarterCh     = (*Buffer)[0];
    std::uint8_t LastClass = impl::combiningClassOf(StarterCh);
    (*Buffer)[Write++]     = StarterCh;
    for (std::size_t I = 1; I < Buffer->size(); ++I) {
        const char32_t Current   = (*Buffer)[I];
        const std::uint8_t Class = impl::combiningClassOf(Current);
        if (LastClass == 0 || LastClass < Class) {
            char32_t Composed = impl::composePair(StarterCh, Current);
            if (Composed == 0) {
                Composed = composeHangul(StarterCh, Current);
            }
            if (Composed != 0) {
                // 与 starter 组合成功: 覆盖 starter 槽并丢弃当前标记
                (*Buffer)[StarterPos] = Composed;
                StarterCh             = Composed;
                LastClass             = 0; // 组合结果组合类恒 0
                continue;
            }
        }
        if (Class == 0) {
            StarterPos = Write; // 压实后的 starter 落点
            StarterCh  = Current;
        }
        LastClass = Class;
        (*Buffer)[Write++] = Current;
    }
    Buffer->resize(Write);
}
} // namespace impl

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
        impl::decompose(CodePoint, Compatible, &Buffer);
        P = unicode::Advance<CharType>::next(P, End);
    }
    impl::canonicalOrder(&Buffer);
    if (DoCompose) {
        impl::compose(&Buffer);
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
