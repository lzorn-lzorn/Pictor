//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_UNICODE_HPP
#define PICTOR_INFRA_UNICODE_HPP

/**
 * @file Unicode.hpp
 * @brief UTF-8 / UTF-16 / UTF-32 编解码、合法性校验、Unicode 空白表与跨编码比较。
 *
 * 解码前提: 除显式校验函数外, 其余解码函数假设输入为"合法编码"
 * (库内部恒维持该不变量, 合法性只在边界层校验一次)。
 * 全部为无分配、noexcept 的原语, 供视图层与算法层组合。
 */

#include <cstddef>
#include <cstdint>

#include <infra/common/VersionCompatibility.hpp>

namespace infra{
namespace unicode{
constexpr char32_t ReplacementCodePoint = 0xFFFD; // U+FFFD: 宽松解码的替换码点

// ---------------------------------------------------------------------------
// 基础判定
// ---------------------------------------------------------------------------

/** @return 字节是否为 UTF-8 后续字节(10xxxxxx) */
inline bool isUtf8Continuation(std::uint8_t Byte) noexcept {
    return (Byte & 0xC0u) == 0x80u;
}

inline bool isHighSurrogate(char32_t CodePoint) noexcept {
    return CodePoint >= 0xD800 && CodePoint <= 0xDBFF;
}

inline bool isLowSurrogate(char32_t CodePoint) noexcept {
    return CodePoint >= 0xDC00 && CodePoint <= 0xDFFF;
}

inline bool isSurrogate(char32_t CodePoint) noexcept {
    return CodePoint >= 0xD800 && CodePoint <= 0xDFFF;
}

// ---------------------------------------------------------------------------
// UTF-8
// ---------------------------------------------------------------------------

/**
 * @brief 首字节 → 编码单元数
 * @param P 指向合法 UTF-8 序列的首字节
 * @return 1..4
 */
inline std::uint32_t getUTF8UnitCount(const char *P) noexcept {
    const auto Lead = static_cast<std::uint8_t>(P[0]);
    if (Lead < 0x80u) {
        return 1;
    }
    if ((Lead & 0xE0u) == 0xC0u) {
        return 2;
    }
    if ((Lead & 0xF0u) == 0xE0u) {
        return 3;
    }
    return 4;
}

/**
 * @brief 解码一个 UTF-8 码点
 * @param P 指向合法 UTF-8 序列首字节
 * @return 码点值
 */
inline char32_t decodeUtf8(const char *P) noexcept {
    const auto B0 = static_cast<std::uint8_t>(P[0]);
    if (B0 < 0x80u) {
        return static_cast<char32_t>(B0);
    }
    if ((B0 & 0xE0u) == 0xC0u) {
        return static_cast<char32_t>(((B0 & 0x1Fu) << 6) | (static_cast<std::uint8_t>(P[1]) & 0x3Fu));
    }
    if ((B0 & 0xF0u) == 0xE0u) {
        return static_cast<char32_t>(((B0 & 0x0Fu) << 12) |
                                     ((static_cast<std::uint8_t>(P[1]) & 0x3Fu) << 6) |
                                     (static_cast<std::uint8_t>(P[2]) & 0x3Fu));
    }
    return static_cast<char32_t>(((B0 & 0x07u) << 18) |
                                 ((static_cast<std::uint8_t>(P[1]) & 0x3Fu) << 12) |
                                 ((static_cast<std::uint8_t>(P[2]) & 0x3Fu) << 6) |
                                 (static_cast<std::uint8_t>(P[3]) & 0x3Fu));
}

/**
 * @brief 编码一个码点为 UTF-8
 * @param CodePoint 码点值; 必须合法(非代理区, <= 0x10FFFF)
 * @param Out 输出缓冲; 至少 4 字节
 * @return 写出的字节数 1..4
 */
inline std::uint32_t encodeUtf8(char32_t CodePoint, char *Out) noexcept {
    if (CodePoint < 0x80u) {
        Out[0] = static_cast<char>(CodePoint);
        return 1;
    }
    if (CodePoint < 0x800u) {
        Out[0] = static_cast<char>(0xC0u | (CodePoint >> 6));
        Out[1] = static_cast<char>(0x80u | (CodePoint & 0x3Fu));
        return 2;
    }
    if (CodePoint < 0x10000u) {
        Out[0] = static_cast<char>(0xE0u | (CodePoint >> 12));
        Out[1] = static_cast<char>(0x80u | ((CodePoint >> 6) & 0x3Fu));
        Out[2] = static_cast<char>(0x80u | (CodePoint & 0x3Fu));
        return 3;
    }
    Out[0] = static_cast<char>(0xF0u | (CodePoint >> 18));
    Out[1] = static_cast<char>(0x80u | ((CodePoint >> 12) & 0x3Fu));
    Out[2] = static_cast<char>(0x80u | ((CodePoint >> 6) & 0x3Fu));
    Out[3] = static_cast<char>(0x80u | (CodePoint & 0x3Fu));
    return 4;
}

/**
 * @brief 严格校验 UTF-8(结构、过长编码、代理区、上界)
 * @param Data 字节序列
 * @param Count 字节数
 * @return 是否整体合法
 * @note 内部用 reinterpret_cast 按字节扫描, 非 constexpr
 */
inline bool isValidUtf8(const char *Data, std::size_t Count) noexcept {
    const auto *Bytes = reinterpret_cast<const std::uint8_t *>(Data);
    std::size_t I             = 0;
    while (I < Count) {
        const std::uint8_t Lead = Bytes[I];
        if (Lead < 0x80u) {
            ++I;
            continue;
        }
        std::uint32_t Units;
        char32_t CodePoint;
        if ((Lead & 0xE0u) == 0xC0u) {
            Units     = 2;
            CodePoint = static_cast<char32_t>(Lead & 0x1Fu);
        }
        else if ((Lead & 0xF0u) == 0xE0u) {
            Units     = 3;
            CodePoint = static_cast<char32_t>(Lead & 0x0Fu);
        }
        else if ((Lead & 0xF8u) == 0xF0u) {
            Units     = 4;
            CodePoint = static_cast<char32_t>(Lead & 0x07u);
        }
        else {
            return false;
        }
        if (I + Units > Count) {
            return false;
        }
        for (std::uint32_t U = 1; U < Units; ++U) {
            const std::uint8_t Cont = Bytes[I + U];
            if ((Cont & 0xC0u) != 0x80u) {
                return false;
            }
            CodePoint = static_cast<char32_t>((CodePoint << 6) | (Cont & 0x3Fu));
        }
        // 过长编码: 2 字节起点最少 0x80, 3 字节最少 0x800, 4 字节最少 0x10000
        if ((Units == 2 && CodePoint < 0x80u) || (Units == 3 && CodePoint < 0x800u) ||
            (Units == 4 && CodePoint < 0x10000u)) {
            return false;
        }
        if (CodePoint > 0x10FFFFu || isSurrogate(CodePoint)) {
            return false;
        }
        I += Units;
    }
    return true;
}

// ---------------------------------------------------------------------------
// UTF-16
// ---------------------------------------------------------------------------

/**
 * @brief 首单元 → 编码单元数(代理对折叠)
 * @param P 指向合法 UTF-16 序列首单元
 * @return 1 或 2
 */
inline std::uint32_t utf16UnitCount(const char16_t *P) noexcept {
    const auto Unit = static_cast<char32_t>(P[0]);
    return isHighSurrogate(Unit) ? 2u : 1u;
}

/**
 * @brief 解码一个 UTF-16 码点
 * @param P 指向合法 UTF-16 序列首单元
 * @return 码点值(高代理后必须跟随低代理)
 */
inline char32_t decodeUtf16(const char16_t *P) noexcept {
    const auto First = static_cast<char32_t>(P[0]);
    if (!isHighSurrogate(First)) {
        return First;
    }
    const auto Second = static_cast<char32_t>(P[1]);
    return 0x10000u + ((First - 0xD800u) << 10) + (Second - 0xDC00u);
}

/**
 * @brief 编码一个码点为 UTF-16
 * @param CodePoint 码点值; 必须合法
 * @param Out 输出缓冲; 至少 2 单元
 * @return 写出的单元数 1 或 2
 */
inline std::uint32_t encodeUtf16(char32_t CodePoint, char16_t *Out) noexcept {
    if (CodePoint < 0x10000u) {
        Out[0] = static_cast<char16_t>(CodePoint);
        return 1;
    }
    const char32_t Adjusted = CodePoint - 0x10000u;
    Out[0]                  = static_cast<char16_t>(0xD800u + (Adjusted >> 10));
    Out[1]                  = static_cast<char16_t>(0xDC00u + (Adjusted & 0x3FFu));
    return 2;
}

/**
 * @brief 严格校验 UTF-16(无未配对代理)
 * @param Data 单元序列
 * @param Count 单元数
 * @return 是否整体合法
 */
CONSTEXPR inline bool isValidUtf16(const char16_t *Data, std::size_t Count) noexcept {
    std::size_t I = 0;
    while (I < Count) {
        const auto Unit = static_cast<char32_t>(Data[I]);
        if (isHighSurrogate(Unit)) {
            if (I + 1 >= Count || !isLowSurrogate(static_cast<char32_t>(Data[I + 1]))) {
                return false;
            }
            I += 2;
        }
        else if (isLowSurrogate(Unit)) {
            return false;
        }
        else {
            ++I;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 解码/推进的分派(供迭代器与算法层复用)
// ---------------------------------------------------------------------------

/**
 * @brief 按字符类型解码码点(假设输入合法)
 * @tparam CharType char / char16_t / char32_t
 */
template<typename CharType>
struct Decoder;

template<>
struct Decoder<char> {
    static char32_t decode(const char *P, std::uint32_t *OutUnits) noexcept {
        const std::uint32_t Units = getUTF8UnitCount(P);
        if (OutUnits) {
            *OutUnits = Units;
        }
        return decodeUtf8(P);
    }
};

template<>
struct Decoder<char16_t> {
    static char32_t decode(const char16_t *P, std::uint32_t *OutUnits) noexcept {
        const std::uint32_t Units = utf16UnitCount(P);
        if (OutUnits) {
            *OutUnits = Units;
        }
        return decodeUtf16(P);
    }
};

template<>
struct Decoder<char32_t> {
    static char32_t decode(const char32_t *P, std::uint32_t *OutUnits) noexcept {
        if (OutUnits) {
            *OutUnits = 1;
        }
        return *P;
    }
};

/**
 * @brief 按字符类型编码码点(假设码点合法: 非代理区, <= 0x10FFFF)
 * @tparam CharType char / char16_t / char32_t
 */
template<typename CharType>
struct Encoder;

template<>
struct Encoder<char> {
    static std::uint32_t encode(char32_t CodePoint, char *Out) noexcept {
        return encodeUtf8(CodePoint, Out);
    }
};

template<>
struct Encoder<char16_t> {
    static std::uint32_t encode(char32_t CodePoint, char16_t *Out) noexcept {
        return encodeUtf16(CodePoint, Out);
    }
};

template<>
struct Encoder<char32_t> {
    static std::uint32_t encode(char32_t CodePoint, char32_t *Out) noexcept {
        Out[0] = CodePoint;
        return 1;
    }
};

/**
 * @brief 按字符类型前进/回退一个码点(假设输入合法)
 * @tparam CharType char / char16_t / char32_t
 */
template<typename CharType>
struct Advance;

template<>
struct Advance<char> {
    static const char *next(const char *P, const char *End) noexcept {
        if (P == End) {
            return End;
        }
        const std::uint32_t Units = getUTF8UnitCount(P);
        return static_cast<std::size_t>(End - P) >= Units ? P + Units : End;
    }

    static const char *prev(const char *Begin, const char *P) noexcept {
        if (P == Begin) {
            return Begin;
        }
        --P;
        while (P != Begin && isUtf8Continuation(static_cast<std::uint8_t>(*P))) {
            --P;
        }
        return P;
    }
};

template<>
struct Advance<char16_t> {
    static const char16_t *next(const char16_t *P, const char16_t *End) noexcept {
        if (P == End) {
            return End;
        }
        const std::uint32_t Units = utf16UnitCount(P);
        return static_cast<std::size_t>(End - P) >= Units ? P + Units : End;
    }

    static const char16_t *prev(const char16_t *Begin, const char16_t *P) noexcept {
        if (P == Begin) {
            return Begin;
        }
        if (P - Begin >= 2 && isHighSurrogate(static_cast<char32_t>(P[-2])) &&
            isLowSurrogate(static_cast<char32_t>(P[-1]))) {
            return P - 2;
        }
        return P - 1;
    }
};

template<>
struct Advance<char32_t> {
    static const char32_t *next(const char32_t *P, const char32_t *End) noexcept {
        return P == End ? End : P + 1;
    }

    static const char32_t *prev(const char32_t *Begin, const char32_t *P) noexcept {
        return P == Begin ? Begin : P - 1;
    }
};

// ---------------------------------------------------------------------------
// Unicode 空白(与 Python str.isspace / str.strip 一致, 不依赖 locale)
// ---------------------------------------------------------------------------

constexpr char32_t WhitespaceCodePoints[] = {
    0x0009,
    0x000A,
    0x000B,
    0x000C,
    0x000D,
    0x001C,
    0x001D,
    0x001E,
    0x001F,
    0x0020,
    0x0085,
    0x00A0,
    0x1680,
    0x2000,
    0x2001,
    0x2002,
    0x2003,
    0x2004,
    0x2005,
    0x2006,
    0x2007,
    0x2008,
    0x2009,
    0x200A,
    0x2028,
    0x2029,
    0x202F,
    0x205F,
    0x3000,
};

/**
 * @brief 码点是否属于 Unicode 空白(表驱动, 跨平台确定)
 * @param CodePoint 码点值
 */
CONSTEXPR inline bool isWhitespace(char32_t CodePoint) noexcept {
    // 快路径: ASCII 区间
    if (CodePoint <= 0x20u) {
        return (CodePoint >= 0x09u && CodePoint <= 0x0Du) ||
               (CodePoint >= 0x1Cu && CodePoint <= 0x20u);
    }
    for (std::size_t I = 0; I < sizeof(WhitespaceCodePoints) / sizeof(WhitespaceCodePoints[0]); ++I) {
        if (WhitespaceCodePoints[I] == CodePoint) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 码点是否在给定码点集合内(线性查找; 集合小时使用)
 * @param CodePoint 码点值
 * @param Set 码点集合(升序任意均可)
 * @param SetCount 集合大小
 */
CONSTEXPR inline bool isInCodePointSet(char32_t CodePoint,
                                                const char32_t *Set,
                                                std::size_t SetCount) noexcept {
    for (std::size_t I = 0; I < SetCount; ++I) {
        if (Set[I] == CodePoint) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// 跨编码比较(解码比较, 不转码不分配)
// ---------------------------------------------------------------------------

/**
 * @brief 跨编码码点相等比较(UTF-8/16/32 任意组合)
 * @param A 第一个序列(合法编码)
 * @param ACount A 的单元数
 * @param B 第二个序列(合法编码)
 * @param BCount B 的单元数
 * @return 码点序列是否完全相等
 */
template<typename CharTypeA, typename CharTypeB>
inline bool codepointsEqual(const CharTypeA *A,
                            std::size_t ACount,
                            const CharTypeB *B,
                            std::size_t BCount) noexcept {
    const CharTypeA *ACursor = A;
    const CharTypeB *BCursor = B;
    const CharTypeA *AEnd    = A + ACount;
    const CharTypeB *BEnd    = B + BCount;
    while (ACursor != AEnd && BCursor != BEnd) {
        if (Decoder<CharTypeA>::decode(ACursor, nullptr) != Decoder<CharTypeB>::decode(BCursor, nullptr)) {
            return false;
        }
        ACursor = Advance<CharTypeA>::next(ACursor, AEnd);
        BCursor = Advance<CharTypeB>::next(BCursor, BEnd);
    }
    return ACursor == AEnd && BCursor == BEnd;
}

/**
 * @brief 跨编码码点序比较(UTF-8/16/32 任意组合)
 * @param A 第一个序列(合法编码)
 * @param ACount A 的单元数
 * @param B 第二个序列(合法编码)
 * @param BCount B 的单元数
 * @return <0 表示 A 在 B 前, >0 表示 A 在 B 后, 0 表示相等(码点序)
 */
template<typename CharTypeA, typename CharTypeB>
inline int codepointsCompare(const CharTypeA *A,
                             std::size_t ACount,
                             const CharTypeB *B,
                             std::size_t BCount) noexcept {
    const CharTypeA *ACursor = A;
    const CharTypeB *BCursor = B;
    const CharTypeA *AEnd    = A + ACount;
    const CharTypeB *BEnd    = B + BCount;
    while (ACursor != AEnd && BCursor != BEnd) {
        const char32_t CodePointA = Decoder<CharTypeA>::decode(ACursor, nullptr);
        const char32_t CodePointB = Decoder<CharTypeB>::decode(BCursor, nullptr);
        if (CodePointA != CodePointB) {
            return CodePointA < CodePointB ? -1 : 1;
        }
        ACursor = Advance<CharTypeA>::next(ACursor, AEnd);
        BCursor = Advance<CharTypeB>::next(BCursor, BEnd);
    }
    if (ACursor != AEnd) {
        return 1;
    }
    if (BCursor != BEnd) {
        return -1;
    }
    return 0;
}
} // namespace unicode
} // namespace infra

#endif //PICTOR_INFRA_UNICODE_HPP
