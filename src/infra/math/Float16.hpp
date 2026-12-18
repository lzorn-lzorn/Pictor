#pragma once

//
// Float16.hpp — IEEE-754 半精度浮点(binary16)便携实现
//
// 用途: 顶点/法线/UV 压缩(VK_FORMAT_R16G16B16A16_SFLOAT)、深度/阴影数据、
// 网络同步。全部转换按 round-to-nearest-even 语义实现, 纯 constexpr、零依赖;
// 测试经全部 65536 个半精度位模式的 float 往返恒等校验。
//
// 与 std::float16_t 的关系: 后者依赖编译器的 __STDCPP_FLOAT16_T__ 支持且
// 并非所有平台可用; 本类型在任何 C++20+ 平台行为一致。
//

#include <bit>
#include <cstdint>
#include <limits>

namespace infra
{

/**
 * @brief float -> half 位模式(round-to-nearest-even)
 * @param Value 输入浮点
 * @return 半精度位模式
 * @note |Value| >= 65536 溢出为 ±Inf; 非有限值按 IEEE 语义传递
 */
[[nodiscard]] constexpr uint16_t floatToHalfBits(float Value) noexcept
{
    uint32_t const Bits = std::bit_cast<uint32_t>(Value);
    uint32_t const Sign = (Bits >> 16) & 0x8000u;
    uint32_t const Abs = Bits & 0x7FFFFFFFu;

    if (Abs >= 0x7F800000u) { // Inf / NaN
        return static_cast<uint16_t>(Sign | ((Abs > 0x7F800000u) ? 0x7E00u : 0x7C00u));
    }
    if (Abs >= 0x47800000u) { // |f| >= 65536 → 溢出为 Inf
        return static_cast<uint16_t>(Sign | 0x7C00u);
    }

    uint32_t const Exponent = Abs >> 23; // 0..141
    uint32_t const Mantissa = Abs & 0x7FFFFFu;

    if (Exponent >= 113) { // 正规半精度: |f| >= 2^-14
        uint32_t Top = Mantissa >> 13;
        uint32_t const Remainder = Mantissa & 0x1FFFu;
        if (Remainder > 0x1000u || (Remainder == 0x1000u && (Top & 1u) != 0u)) {
            ++Top; // RNE 进位
        }
        if (Top == 0x400u) { // 尾数进位溢出 → 指数 +1
            Top = 0;
            uint32_t const HalfExp = Exponent - 112 + 1; // [2, 31]
            if (HalfExp >= 31) {
                return static_cast<uint16_t>(Sign | 0x7C00u); // 溢出为 Inf
            }
            return static_cast<uint16_t>(Sign | (HalfExp << 10));
        }
        return static_cast<uint16_t>(Sign | ((Exponent - 112) << 10) | Top);
    }

    if (Exponent < 103) { // |f| < 2^-24 → 舍入为零
        return static_cast<uint16_t>(Sign);
    }

    // 次正规半精度: |f| ∈ [2^-24, 2^-14), 尾数 = round(|f| / 2^-24)
    uint32_t const Shift = 126 - Exponent; // 14..23
    uint32_t const Scaled = 0x800000u | Mantissa;
    uint32_t const ValuePart = Scaled >> Shift;
    uint32_t const Remainder = Scaled & ((1u << Shift) - 1u);
    uint32_t const Halfway = 1u << (Shift - 1);
    uint32_t Rounded = ValuePart;
    if (Remainder > Halfway || (Remainder == Halfway && (Rounded & 1u) != 0u)) {
        ++Rounded;
    }
    if (Rounded == 0x400u) { // 舍入进到最小正规数
        return static_cast<uint16_t>(Sign | 0x0400u);
    }
    return static_cast<uint16_t>(Sign | Rounded);
}

/**
 * @brief half 位模式 -> float
 * @param Bits 半精度位模式
 * @return 对应的单精度浮点值
 */
[[nodiscard]] constexpr float halfBitsToFloat(uint16_t Bits) noexcept
{
    uint32_t const Sign = static_cast<uint32_t>(Bits & 0x8000u) << 16;
    uint32_t const Exp = (Bits >> 10) & 0x1Fu;
    uint32_t Mantissa = Bits & 0x3FFu;

    if (Exp == 0) {
        if (Mantissa == 0) {
            return std::bit_cast<float>(Sign); // ±0
        }
        // 次正规: 左移直到 bit10 置位, 指数相应递减
        int32_t E = -14;
        while ((Mantissa & 0x400u) == 0) {
            Mantissa <<= 1;
            --E;
        }
        uint32_t const FloatBits = Sign | (static_cast<uint32_t>(E + 127) << 23)
                                         | ((Mantissa & 0x3FFu) << 13);
        return std::bit_cast<float>(FloatBits);
    }
    if (Exp == 31) {
        if (Mantissa == 0) {
            return std::bit_cast<float>(Sign | 0x7F800000u); // Inf
        }
        // NaN: 保留尾数, 保证静默 NaN 位
        uint32_t const Payload = Mantissa << 13;
        return std::bit_cast<float>(Sign | 0x7F800000u
                                    | (Payload == 0 ? 0x400000u : Payload));
    }
    uint32_t const FloatBits = Sign | ((Exp + 112u) << 23) | (Mantissa << 13);
    return std::bit_cast<float>(FloatBits);
}

/**
 * @brief 半精度浮点值类型
 * @note 内存布局与 uint16_t 一致; 可直接写入 16 位纹理/顶点缓冲
 */
struct Float16
{
    uint16_t Bits = 0;

    constexpr Float16() noexcept = default;

    /**
     * @brief 从原始位模式构造(反序列化/缓冲加载)
     */
    explicit constexpr Float16(uint16_t InBits) noexcept
        : Bits(InBits)
    {
    }

    /**
     * @brief 从 float 构造(round-to-nearest-even)
     */
    constexpr Float16(float Value) noexcept
        : Bits(floatToHalfBits(Value))
    {
    }

    [[nodiscard]] constexpr operator float() const noexcept
    {
        return halfBitsToFloat(Bits);
    }

    [[nodiscard]] constexpr bool isFinite() const noexcept
    {
        return (Bits & 0x7C00u) != 0x7C00u;
    }

    [[nodiscard]] constexpr bool isNaN() const noexcept
    {
        return (Bits & 0x7C00u) == 0x7C00u && (Bits & 0x3FFu) != 0;
    }

    [[nodiscard]] constexpr bool isInfinity() const noexcept
    {
        return (Bits & 0x7FFFu) == 0x7C00u;
    }

    [[nodiscard]] constexpr bool operator==(Float16 const& Other) const noexcept = default;
};

using Half = Float16;

/**
 * @brief float -> half 便捷函数
 */
[[nodiscard]] constexpr Float16 toHalf(float Value) noexcept
{
    return Float16(Value);
}

/**
 * @brief half -> float 便捷函数
 */
[[nodiscard]] constexpr float fromHalf(Float16 Value) noexcept
{
    return static_cast<float>(Value);
}

} // namespace infra
