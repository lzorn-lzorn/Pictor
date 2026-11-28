//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_PARSE_HPP
#define PICTOR_INFRA_PARSE_HPP

/**
 * @file Parse.hpp
 * @brief 字符串 ↔ 数值(infra::parse): 整数任意进制解析与格式化、浮点解析与格式化。
 *
 * - 解析跳过前导空白(同 Python int()/float()); 整数支持 2..36 进制;
 * - 解析失败返回空(infra::compat::nullopt), 不抛异常;
 * - 整数解析为手写实现(跨标准确定性); 浮点经 compat::to_chars/from_chars 垫片
 *   (C++17 起为 std 精确实现, C++11 回退 strtod/snprintf);
 * - 格式化写入 BasicString<char> 尾部(append 族), 无中间 std::string。
 */

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <infra/common/VersionCompatibility.hpp>
#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/StringView.hpp>

namespace infra{
namespace parse{
namespace parse_detail{
inline int digitValueOf(char C) noexcept {
    if (C >= '0' && C <= '9') {
        return C - '0';
    }
    if (C >= 'a' && C <= 'z') {
        return C - 'a' + 10;
    }
    if (C >= 'A' && C <= 'Z') {
        return C - 'A' + 10;
    }
    return -1;
}

inline char digitCharOf(std::uint32_t Digit) noexcept {
    return Digit < 10
               ? static_cast<char>('0' + Digit)
               : static_cast<char>('a' + (Digit - 10));
}

// 解析 [Pos, 末尾): 跳过空白, 可选符号, 至少一位数字, 溢出检测
template<bool IsSigned>
struct IntParser {
    static compat::Optional<std::uint64_t> parse(StringView View,
                                                 int Base,
                                                 bool *OutNegative) noexcept {
        const char *P   = View.data();
        const char *End = View.data() + View.size();
        while (P != End && (*P == ' ' || *P == '\t' || *P == '\n' || *P == '\r' || *P == '\f' ||
                            *P == '\v')) {
            ++P;
        }
        bool Negative = false;
        if (P != End && (*P == '+' || *P == '-')) {
            Negative = (*P == '-');
            ++P;
        }
        if (!IsSigned && Negative) {
            return compat::nullopt; // 无符号解析不接受负号
        }
        if (P == End) {
            return compat::nullopt;
        }
        // 上限: 无符号为全 1; 有符号按符号位区分(负向可表示到 2^63)
        const std::uint64_t Max = !IsSigned
                                      ? ~static_cast<std::uint64_t>(0)
                                      : (Negative
                                             ? (static_cast<std::uint64_t>(1) << 63)
                                             : (static_cast<std::uint64_t>(1) << 63) - 1);
        std::uint64_t Value        = 0;
        bool Any                   = false;
        const auto Base64 = static_cast<std::uint64_t>(Base);
        while (P != End) {
            const int Digit = digitValueOf(*P);
            if (Digit < 0 || Digit >= Base) {
                break; // 遇到非法字符: 解析到此为止
            }
            if (Value > (Max - static_cast<std::uint64_t>(Digit)) / Base64) {
                return compat::nullopt; // 溢出
            }
            Value = Value * Base64 + static_cast<std::uint64_t>(Digit);
            Any   = true;
            ++P;
        }
        if (!Any) {
            return compat::nullopt;
        }
        *OutNegative = Negative;
        return compat::Optional<std::uint64_t>(Value);
    }
};
} // namespace parse_detail

/**
 * @brief 解析有符号整数(跳过前导空白)
 * @param View 输入视图
 * @param Base 进制 2..36; 非法进制返回空
 * @return 解析结果; 失败返回空(infra::compat::nullopt)
 * @note 解析在前导空白/符号/数字之后遇到非法字符即停止(前缀语义);
 *       要求完整消费请自行比较返回位置
 */
inline compat::Optional<std::int64_t> parseInt(StringView View, int Base = 10) {
    if (Base < 2 || Base > 36) {
        return compat::nullopt;
    }
    bool Negative                             = false;
    compat::Optional<std::uint64_t> Magnitude = parse_detail::IntParser<true>::parse(View, Base, &Negative);
    if (!Magnitude) {
        return compat::nullopt;
    }
    const std::uint64_t Value = *Magnitude;
    if (!Negative) {
        if (Value > static_cast<std::uint64_t>(INT64_MAX)) {
            return compat::nullopt;
        }
        return compat::Optional<std::int64_t>(static_cast<std::int64_t>(Value));
    }
    // 负向: 允许表示 INT64_MIN
    return compat::Optional<std::int64_t>(Value == (std::uint64_t(1) << 63)
                                              ? INT64_MIN
                                              : -static_cast<std::int64_t>(Value));
}

/**
 * @brief 解析无符号整数(跳过前导空白)
 * @param View 输入视图
 * @param Base 进制 2..36; 非法进制返回空
 * @return 解析结果; 失败返回空
 */
inline compat::Optional<std::uint64_t> parseUInt(StringView View, int Base = 10) {
    if (Base < 2 || Base > 36) {
        return compat::nullopt;
    }
    bool Negative                         = false;
    compat::Optional<std::uint64_t> Value = parse_detail::IntParser<false>::parse(View, Base, &Negative);
    if (!Value || Negative) {
        return compat::nullopt;
    }
    return Value;
}

/**
 * @brief 解析浮点数(跳过前导空白; 经 compat::from_chars 垫片)
 * @param View 输入视图
 * @return 解析结果; 失败返回空
 */
inline compat::Optional<double> parseFloat(StringView View) {
    const char *P   = View.data();
    const char *End = View.data() + View.size();
    while (P != End && (*P == ' ' || *P == '\t' || *P == '\n' || *P == '\r' || *P == '\f' ||
                        *P == '\v')) {
        ++P;
    }
    if (P == End) {
        return compat::nullopt;
    }
    double Value                      = 0;
    const compat::from_chars_result R = compat::from_chars(P, End, Value);
    if (R.ec != std::errc()) {
        return compat::nullopt;
    }
    return compat::Optional<double>(Value);
}

/**
 * @brief 整数格式化并追加到字符串尾部
 * @param Out 目标字符串
 * @param Value 整数
 * @param Base 进制 2..36; 非法进制不写出任何内容
 * @note 一次写满, 无中间临时
 */
template<typename IntegerType>
inline void appendInt(BasicString<char> &Out, IntegerType Value, int Base = 10) {
    static_assert(std::is_integral<IntegerType>::value, "appendInt: 要求整数类型");
    if (Base < 2 || Base > 36) {
        return;
    }
    typedef typename std::make_unsigned<IntegerType>::type UnsignedType;
    const bool Negative    = std::is_signed<IntegerType>::value && Value < 0;
    auto Magnitude = static_cast<UnsignedType>(Value);
    if (Negative) {
        // 避免取负溢出(INT_MIN): 先 +1 取负再补 1
        Magnitude = static_cast<UnsignedType>(0) - (static_cast<UnsignedType>(Value + 1)) + 1;
    }
    char Buffer[68];
    std::size_t Pos            = sizeof(Buffer);
    const std::uint32_t Base32 = static_cast<std::uint32_t>(Base);
    do {
        Buffer[--Pos] = parse_detail::digitCharOf(static_cast<std::uint32_t>(Magnitude % Base32));
        Magnitude     = static_cast<UnsignedType>(Magnitude / Base32);
    }
    while (Magnitude != 0);
    if (Negative) {
        Buffer[--Pos] = '-';
    }
    Out.append(Buffer + Pos, sizeof(Buffer) - Pos);
}

/** @brief 浮点格式化并追加到字符串尾部(经 compat::to_chars 垫片, 最短往返表示) */
inline void appendFloat(BasicString<char> &Out, double Value) {
    char Buffer[64];
    const compat::to_chars_result R = compat::to_chars(Buffer, Buffer + sizeof(Buffer) - 1, Value);
    Out.append(Buffer, static_cast<std::size_t>(R.ptr - Buffer));
}

/**
 * @brief 整数 → 字符串
 * @param Value 整数
 * @param Base 进制 2..36
 */
template<typename IntegerType>
inline BasicString<char> toString(IntegerType Value, int Base = 10) {
    BasicString<char> Result;
    appendInt(Result, Value, Base);
    return Result;
}

/** @brief 浮点 → 字符串 */
inline BasicString<char> toString(double Value) {
    BasicString<char> Result;
    appendFloat(Result, Value);
    return Result;
}

/** @brief 浮点 → 字符串 */
inline BasicString<char> toString(float Value) {
    return toString(static_cast<double>(Value));
}
} // namespace parse
} // namespace infra

#endif //PICTOR_INFRA_PARSE_HPP
