#pragma once

//
// ColorSpace.hpp — 色彩空间转换与色度适应
//
// 覆盖: 线性 sRGB <-> CIE XYZ <-> Rec.2020 的色域矩阵, Bradford 色度适应
// (白平衡), 曝光。所有矩阵均为国际标准常数值; 输入输出均为线性 RGB。
//

#include "Color.hpp"
#include "Matrix.hpp"

namespace infra
{

/**
 * @brief 线性 sRGB -> CIE XYZ(D65 白点, Rec.709 原色)
 */
inline constexpr Mat3f SrgbToXyz {{{
    {0.4124564f, 0.3575761f, 0.1804375f},
    {0.2126729f, 0.7151522f, 0.0721750f},
    {0.0193339f, 0.1191920f, 0.9503041f},
}}};

/**
 * @brief CIE XYZ -> 线性 sRGB(D65 白点)
 */
inline constexpr Mat3f XyzToSrgb {{{
    {3.2404542f, -1.5371385f, -0.4985314f},
    {-0.9692660f, 1.8760108f, 0.0415560f},
    {0.0556434f, -0.2040259f, 1.0572252f},
}}};

/**
 * @brief 线性 Rec.2020 -> CIE XYZ(D65 白点)
 */
inline constexpr Mat3f Rec2020ToXyz {{{
    {0.6369580f, 0.1446169f, 0.1688810f},
    {0.2627002f, 0.6779981f, 0.0593017f},
    {0.0000000f, 0.0280727f, 1.0609851f},
}}};

/**
 * @brief CIE XYZ -> 线性 Rec.2020(D65 白点)
 */
inline constexpr Mat3f XyzToRec2020 {{{
    {1.7166512f, -0.3556708f, -0.2533663f},
    {-0.6666844f, 1.6164812f, 0.0157685f},
    {0.0176399f, -0.0427706f, 0.9421031f},
}}};

/**
 * @brief 线性 sRGB <-> 线性 Rec.2020(经 XYZ 连接, 供宽色域工作空间)
 */
inline constexpr Mat3f SrgbToRec2020 = multiply(XyzToRec2020, SrgbToXyz);
inline constexpr Mat3f Rec2020ToSrgb = multiply(XyzToSrgb, Rec2020ToXyz);

/**
 * @brief Bradford 色度适应矩阵: 把颜色从 SrcWhite 白点适应到 DstWhite 白点
 * @param SrcWhite 源白点(CIE XYZ)
 * @param DstWhite 目标白点(CIE XYZ)
 * @return 3x3 适应矩阵(应用于线性 RGB 时须先转换到 XYZ)
 */
[[nodiscard]] inline Mat3f bradfordAdaptation(Vec3f const& SrcWhite, Vec3f const& DstWhite) noexcept
{
    // Bradford 锥响应矩阵
    constexpr Mat3f ConeFromXyz {{{
        {0.8951000f, 0.2664000f, -0.1614000f},
        {-0.7502000f, 1.7135000f, 0.0367000f},
        {0.0389000f, -0.0685000f, 1.0296000f},
    }}};
    constexpr Mat3f XyzFromCone {{{
        {0.9869929f, -0.1470543f, 0.1599627f},
        {0.4323053f, 0.5183603f, 0.0492912f},
        {-0.0085287f, 0.0400428f, 0.9684867f},
    }}};

    Vec3f const SourceCone = ConeFromXyz * SrcWhite;
    Vec3f const DestinationCone = ConeFromXyz * DstWhite;
    Mat3f Scale {};
    Scale[0][0] = DestinationCone.x() / (SourceCone.x() != 0.0f ? SourceCone.x() : 1.0f);
    Scale[1][1] = DestinationCone.y() / (SourceCone.y() != 0.0f ? SourceCone.y() : 1.0f);
    Scale[2][2] = DestinationCone.z() / (SourceCone.z() != 0.0f ? SourceCone.z() : 1.0f);
    return multiply(XyzFromCone, multiply(Scale, ConeFromXyz));
}

/**
 * @brief 线性 RGB 色域转换(经 XYZ 连接)
 * @param Color 源线性颜色
 * @param SourceToXyz 源色域 -> XYZ 矩阵
 * @param XyzToDestination XYZ -> 目标色域矩阵
 */
[[nodiscard]] inline LinearColor3D convertGamut(
    LinearColor3D const& Color,
    Mat3f const& SourceToXyz,
    Mat3f const& XyzToDestination) noexcept
{
    Vec3f const Rgb(Color.r(), Color.g(), Color.b());
    Vec3f const Xyz = SourceToXyz * Rgb;
    Vec3f const Result = XyzToDestination * Xyz;
    return LinearColor3D(Result.x(), Result.y(), Result.z()).clamp();
}

/**
 * @brief 白平衡: 线性 RGB 从 SrcWhite 适应到 DstWhite
 * @note 色域保持线性 sRGB; 白点以 CIE XYZ 表示
 */
[[nodiscard]] inline LinearColor3D whiteBalance(
    LinearColor3D const& Color,
    Vec3f const& SrcWhite,
    Vec3f const& DstWhite) noexcept
{
    Mat3f const Adaptation = bradfordAdaptation(SrcWhite, DstWhite);
    Vec3f const Rgb(Color.r(), Color.g(), Color.b());
    Vec3f const Xyz = SrgbToXyz * Rgb;
    Vec3f const Adapted = Adaptation * Xyz;
    Vec3f const Result = XyzToSrgb * Adapted;
    return LinearColor3D(Result.x(), Result.y(), Result.z()).clamp();
}

/**
 * @brief 曝光: 乘以 2^Ev(Ev = +1 亮度翻倍)
 */
[[nodiscard]] inline LinearColor3D exposure(LinearColor3D const& Color, float Ev) noexcept
{
    return Color * std::exp2(Ev);
}

} // namespace infra
