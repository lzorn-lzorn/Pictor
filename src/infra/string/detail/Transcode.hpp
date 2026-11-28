//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_TRANSCODE_HPP
#define PICTOR_INFRA_TRANSCODE_HPP

/**
 * @file Transcode.hpp
 * @brief UTF-8 / UTF-16 / UTF-32 互转(两遍式)与编码检测。
 *
 * 两遍式契约: 先传 Out == nullptr 预检所需单元数(不含空终止), 一次分配后
 * 第二遍写满; 禁止边写边扩容。非法输入按策略处理:
 * - Strict:  报告 EConvResult::InvalidInput, 返回已写出单元数, FirstInvalid 定位;
 * - Replace: 替换为 U+FFFD 并跳过一个输入单元(默认)。
 * 检测(detectEncoding)是边界兜底: 协议自带编码声明时不应依赖启发式。
 */

#include <cstddef>
#include <cstdint>

#include <infra/common/VersionCompatibility.hpp>
#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/StringView.hpp>
#include <infra/string/detail/Unicode.hpp>

namespace infra{
namespace unicode{
/** @brief 非法输入处理策略 */
enum class EOnInvalid {
    Strict, // 遇到非法序列即失败
    Replace // 替换为 U+FFFD 并继续
};

/** @brief 转码结果 */
enum class EConvResult {
    Ok,             // 全部转码完成
    OutputTooSmall, // 输出缓冲不足(当前实现仅用于契约占位)
    InvalidInput    // Strict 策略下遇到非法输入
};

/** @brief 文本编码检测结果 */
enum class EEncoding {
    Utf8,
    Utf16Le,
    Utf16Be,
    Utf32Le,
    Utf32Be,
    Unknown
};

namespace transcode_detail{
// 带策略的单码点解码(逐点结构校验; 合法性整体校验用 isValidUtf8/isValidUtf16)
inline bool decodeCheckedUtf8(const char *P,
                              std::size_t Remaining,
                              EOnInvalid Policy,
                              char32_t *OutCodePoint,
                              std::uint32_t *OutUnits) noexcept {
    if (Remaining == 0) {
        return false;
    }
    const auto Lead = static_cast<std::uint8_t>(P[0]);
    if (Lead < 0x80u) {
        *OutCodePoint = static_cast<char32_t>(Lead);
        *OutUnits     = 1;
        return true;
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
        if (Policy == EOnInvalid::Replace) {
            *OutCodePoint = ReplacementCodePoint;
            *OutUnits     = 1;
            return true;
        }
        return false;
    }
    if (Remaining < Units) {
        if (Policy == EOnInvalid::Replace) {
            *OutCodePoint = ReplacementCodePoint;
            *OutUnits     = 1;
            return true;
        }
        return false;
    }
    for (std::uint32_t U = 1; U < Units; ++U) {
        const auto Cont = static_cast<std::uint8_t>(P[U]);
        if ((Cont & 0xC0u) != 0x80u) {
            if (Policy == EOnInvalid::Replace) {
                *OutCodePoint = ReplacementCodePoint;
                *OutUnits     = 1;
                return true;
            }
            return false;
        }
        CodePoint = static_cast<char32_t>((CodePoint << 6) | (Cont & 0x3Fu));
    }
    if ((Units == 2 && CodePoint < 0x80u) || (Units == 3 && CodePoint < 0x800u) ||
        (Units == 4 && CodePoint < 0x10000u) || CodePoint > 0x10FFFFu || isSurrogate(CodePoint)) {
        if (Policy == EOnInvalid::Replace) {
            *OutCodePoint = ReplacementCodePoint;
            *OutUnits     = 1;
            return true;
        }
        return false;
    }
    *OutCodePoint = CodePoint;
    *OutUnits     = Units;
    return true;
}

inline bool decodeCheckedUtf16(const char16_t *P,
                               std::size_t Remaining,
                               EOnInvalid Policy,
                               char32_t *OutCodePoint,
                               std::uint32_t *OutUnits) noexcept {
    if (Remaining == 0) {
        return false;
    }
    const auto First = static_cast<char32_t>(P[0]);
    if (isLowSurrogate(First)) {
        if (Policy == EOnInvalid::Replace) {
            *OutCodePoint = ReplacementCodePoint;
            *OutUnits     = 1;
            return true;
        }
        return false;
    }
    if (!isHighSurrogate(First)) {
        *OutCodePoint = First;
        *OutUnits     = 1;
        return true;
    }
    if (Remaining < 2 || !isLowSurrogate(static_cast<char32_t>(P[1]))) {
        if (Policy == EOnInvalid::Replace) {
            *OutCodePoint = ReplacementCodePoint;
            *OutUnits     = 1;
            return true;
        }
        return false;
    }
    *OutCodePoint = decodeUtf16(P);
    *OutUnits     = 2;
    return true;
}

inline bool decodeCheckedUtf32(const char32_t *P,
                               std::size_t Remaining,
                               EOnInvalid Policy,
                               char32_t *OutCodePoint,
                               std::uint32_t *OutUnits) noexcept {
    if (Remaining == 0) {
        return false;
    }
    const char32_t CodePoint = P[0];
    if (isSurrogate(CodePoint) || CodePoint > 0x10FFFFu) {
        if (Policy == EOnInvalid::Replace) {
            *OutCodePoint = ReplacementCodePoint;
            *OutUnits     = 1;
            return true;
        }
        return false;
    }
    *OutCodePoint = CodePoint;
    *OutUnits     = 1;
    return true;
}

// 主模板占位实现: 合法实例化(char/char16_t/char32_t)恒走下方显式特化;
// 未支持的字符类型在此触发编译期错误(而非链接期未定义引用)。
template<typename FromCharType>
inline bool decodeChecked(const FromCharType * /*P*/,
                          std::size_t /*Remaining*/,
                          EOnInvalid /*Policy*/,
                          char32_t * /*OutCodePoint*/,
                          std::uint32_t * /*OutUnits*/) noexcept {
    static_assert(string_detail::IsSupportedCharType<FromCharType>::value,
                  "decodeChecked: 仅支持 char / char16_t / char32_t");
    return false;
}

template<>
inline bool decodeChecked<char>(const char *P,
                                std::size_t Remaining,
                                EOnInvalid Policy,
                                char32_t *OutCodePoint,
                                std::uint32_t *OutUnits) noexcept {
    return decodeCheckedUtf8(P, Remaining, Policy, OutCodePoint, OutUnits);
}

template<>
inline bool decodeChecked<char16_t>(const char16_t *P,
                                    std::size_t Remaining,
                                    EOnInvalid Policy,
                                    char32_t *OutCodePoint,
                                    std::uint32_t *OutUnits) noexcept {
    return decodeCheckedUtf16(P, Remaining, Policy, OutCodePoint, OutUnits);
}

template<>
inline bool decodeChecked<char32_t>(const char32_t *P,
                                    std::size_t Remaining,
                                    EOnInvalid Policy,
                                    char32_t *OutCodePoint,
                                    std::uint32_t *OutUnits) noexcept {
    return decodeCheckedUtf32(P, Remaining, Policy, OutCodePoint, OutUnits);
}
} // namespace transcode_detail

/**
 * @brief 通用两遍式转码
 * @param In 输入序列(合法编码不保证, 按策略处理)
 * @param InCount 输入单元数
 * @param Out 输出缓冲; nullptr 表示只预检(不写出)
 * @param Policy 非法输入策略
 * @param Result 出参: 结果(可为 nullptr)
 * @param FirstInvalid 出参: 首个非法输入的单元偏移(可为 nullptr)
 * @return 需要的/写出的输出单元数(不含空终止); Strict 失败时为已写出的部分
 * @note 第二遍调用时必须保证 Out 容量 >= 预检值; 库不感知容量, 由调用方遵守契约
 */
template<typename FromCharType, typename ToCharType>
inline std::size_t transcode(const FromCharType *In,
                             std::size_t InCount,
                             ToCharType *Out,
                             EOnInvalid Policy         = EOnInvalid::Replace,
                             EConvResult *Result       = nullptr,
                             std::size_t *FirstInvalid = nullptr) {
    if (Result) {
        *Result = EConvResult::Ok;
    }
    if (FirstInvalid) {
        *FirstInvalid = 0;
    }
    std::size_t Written = 0;
    std::size_t I       = 0;
    while (I < InCount) {
        char32_t CodePoint  = 0;
        std::uint32_t Units = 0;
        if (!transcode_detail::decodeChecked(In + I, InCount - I, Policy, &CodePoint, &Units)) {
            if (Result) {
                *Result = EConvResult::InvalidInput;
            }
            if (FirstInvalid) {
                *FirstInvalid = I;
            }
            return Written;
        }
        ToCharType Buffer[4];
        const std::uint32_t Need = Encoder<ToCharType>::encode(CodePoint, Buffer);
        if (Out) {
            for (std::uint32_t U = 0; U < Need; ++U) {
                Out[Written + U] = Buffer[U];
            }
        }
        Written += Need;
        I       += Units;
    }
    return Written;
}

/**
 * @brief UTF-8 → UTF-16(物化, 两遍式)
 * @param View 输入 UTF-8 视图
 * @param Policy 非法输入策略
 * @param Result 出参: 结果(可为 nullptr)
 */
inline BasicString<char16_t> doUTF8ToUTF16(StringView View,
                                         EOnInvalid Policy   = EOnInvalid::Replace,
                                         EConvResult *Result = nullptr) {
    BasicString<char16_t> Out;
    const std::size_t Count =
        transcode(View.data(), View.size(), static_cast<char16_t *>(nullptr), Policy, Result);
    Out.resize(Count);
    transcode(View.data(), View.size(), Out.data(), Policy, nullptr);
    return Out;
}

/** @brief UTF-8 → UTF-32(物化, 两遍式; 语义同 utf8ToUtf16) */
inline BasicString<char32_t> doUTF8ToUTF32(StringView View,
                                         EOnInvalid Policy   = EOnInvalid::Replace,
                                         EConvResult *Result = nullptr) {
    BasicString<char32_t> Out;
    const std::size_t Count =
        transcode(View.data(), View.size(), static_cast<char32_t *>(nullptr), Policy, Result);
    Out.resize(Count);
    transcode(View.data(), View.size(), Out.data(), Policy, nullptr);
    return Out;
}

/** @brief UTF-16 → UTF-8(物化, 两遍式; 语义同 utf8ToUtf16) */
inline BasicString<char> doUTF16ToUTF8(StringView16 View,
                                     EOnInvalid Policy   = EOnInvalid::Replace,
                                     EConvResult *Result = nullptr) {
    BasicString<char> Out;
    const std::size_t Count =
        transcode(View.data(), View.size(), static_cast<char *>(nullptr), Policy, Result);
    Out.resize(Count);
    transcode(View.data(), View.size(), Out.data(), Policy, nullptr);
    return Out;
}

/** @brief UTF-16 → UTF-32(物化, 两遍式; 语义同 utf8ToUtf16) */
inline BasicString<char32_t> doUTF16ToUTF32(StringView16 View,
                                          EOnInvalid Policy   = EOnInvalid::Replace,
                                          EConvResult *Result = nullptr) {
    BasicString<char32_t> Out;
    const std::size_t Count =
        transcode(View.data(), View.size(), static_cast<char32_t *>(nullptr), Policy, Result);
    Out.resize(Count);
    transcode(View.data(), View.size(), Out.data(), Policy, nullptr);
    return Out;
}

/** @brief UTF-32 → UTF-8(物化, 两遍式; 语义同 doUTF8ToUTF16) */
inline BasicString<char> doUTF32ToUTF8(StringView32 View,
                                       EOnInvalid Policy   = EOnInvalid::Replace,
                                       EConvResult *Result = nullptr) {
    BasicString<char> Out;
    const std::size_t Count =
        transcode(View.data(), View.size(), static_cast<char *>(nullptr), Policy, Result);
    Out.resize(Count);
    transcode(View.data(), View.size(), Out.data(), Policy, nullptr);
    return Out;
}

/** @brief UTF-32 → UTF-16(物化, 两遍式; 语义同 utf8ToUtf16) */
inline BasicString<char16_t> doUTF32ToUTF16(StringView32 View,
                                          EOnInvalid Policy   = EOnInvalid::Replace,
                                          EConvResult *Result = nullptr) {
    BasicString<char16_t> Out;
    const std::size_t Count =
        transcode(View.data(), View.size(), static_cast<char16_t *>(nullptr), Policy, Result);
    Out.resize(Count);
    transcode(View.data(), View.size(), Out.data(), Policy, nullptr);
    return Out;
}

/**
 * @brief 编码检测: BOM 优先 → UTF-8 合法性 → 零字节分布启发式
 * @param Data 字节序列
 * @param Count 字节数
 * @return 检测结果; 无法判断返回 EEncoding::Unknown
 * @note 边界兜底工具: 协议/文件格式自带编码声明时应直接采用, 不依赖猜测
 */
inline EEncoding detectEncoding(const char *Data, std::size_t Count) noexcept {
    if (Count >= 3 && static_cast<unsigned char>(Data[0]) == 0xEF &&
        static_cast<unsigned char>(Data[1]) == 0xBB &&
        static_cast<unsigned char>(Data[2]) == 0xBF) {
        return EEncoding::Utf8;
    }
    if (Count >= 4 && Data[0] == '\xFF' && Data[1] == '\xFE' && Data[2] == '\0' &&
        Data[3] == '\0') {
        return EEncoding::Utf32Le;
    }
    if (Count >= 4 && Data[0] == '\0' && Data[1] == '\0' && Data[2] == '\xFE' &&
        Data[3] == '\xFF') {
        return EEncoding::Utf32Be;
    }
    if (Count >= 2 && Data[0] == '\xFF' && Data[1] == '\xFE') {
        return EEncoding::Utf16Le;
    }
    if (Count >= 2 && Data[0] == '\xFE' && Data[1] == '\xFF') {
        return EEncoding::Utf16Be;
    }
    if (isValidUtf8(Data, Count)) {
        return EEncoding::Utf8;
    }
    const std::size_t Limit = Count < 64 ? Count : 64;
    std::size_t ZeroEven    = 0;
    std::size_t ZeroOdd     = 0;
    for (std::size_t I = 0; I < Limit; ++I) {
        if (Data[I] == '\0') {
            if ((I % 2) == 0) {
                ++ZeroEven;
            }
            else {
                ++ZeroOdd;
            }
        }
    }
    if (ZeroOdd > Limit / 4 && ZeroOdd > ZeroEven * 2) {
        return EEncoding::Utf16Le; // ASCII 文本: 奇数偏移零字节密集
    }
    if (ZeroEven > Limit / 4 && ZeroEven > ZeroOdd * 2) {
        return EEncoding::Utf16Be;
    }
    return EEncoding::Unknown;
}
} // namespace unicode
} // namespace infra

#endif //PICTOR_INFRA_TRANSCODE_HPP
