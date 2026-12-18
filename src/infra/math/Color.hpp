#pragma once

//
// Color.hpp — 颜色类型族
//
// 类型与语义(色彩空间强类型, 防止双端 gamma 错误):
//   LinearColor3D/4D  float, 线性 RGB(HDR, 分量可超出 [0,1]); 光照计算域
//   SrgbColor3D/4D    float, sRGB 编码值(显示域); 与线性域显式转换
//   Color3D/Color4D   uint8, sRGB 编码值, 内存布局与 uint8_t[3]/[4] 兼容,
//                     可直接写入图像缓冲
//
// 转换路径:
//   精确: toSrgb()/toLinear()(std::pow, IEC 61966-2-1 标准公式)
//   快速: toSrgbFast()/toLinearFast()(多项式/对数近似, 绝对误差 < 2e-5,
//         见 MathFast.hpp), 8-bit 解码走 256 项查找表(逐位精确)
//
// 约定: 光照计算在线性空间完成, 输出前再转 sRGB; 除特别说明外 Alpha 为
// 直通(非预乘)。
//

#include "MathFast.hpp"
#include "Vector.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <random>
#include <string>
#include <string_view>

namespace infra
{

namespace detail
{
/**
 * @brief 单个十六进制字符转换为 0..15 的数值, 大小写不敏感
 * @param Char 十六进制字符
 * @return 对应数值; 非法字符返回 0xFF(哨兵)
 */
[[nodiscard]] constexpr uint8_t hexNibble(char Char) noexcept
{
    if (Char >= '0' && Char <= '9') {
        return static_cast<uint8_t>(Char - '0');
    }
    if (Char >= 'a' && Char <= 'f') {
        return static_cast<uint8_t>(Char - 'a' + 10);
    }
    if (Char >= 'A' && Char <= 'F') {
        return static_cast<uint8_t>(Char - 'A' + 10);
    }
    return 0xFF; // 非法字符哨兵
}

/**
 * @brief 是否为合法十六进制字符(0-9 a-f A-F)
 */
[[nodiscard]] constexpr bool isHexChar(char Char) noexcept
{
    return (Char >= '0' && Char <= '9') || (Char >= 'a' && Char <= 'f') || (Char >= 'A' && Char <= 'F');
}

/**
 * @brief 8-bit sRGB -> 线性 查找表(逐位精确; 静态初始化, std::pow 在部分
 *        标准库实现中尚不支持常量求值, 故非 constexpr)
 */
inline std::array<float, 256> const SrgbByteToLinearTable = [] {
    std::array<float, 256> Table {};
    for (size_t Index = 0; Index < 256; ++Index) {
        float const Channel = static_cast<float>(Index) / 255.0f;
        Table[Index] = Channel <= 0.04045f ? Channel / 12.92f
                                           : std::pow((Channel + 0.055f) / 1.055f, 2.4f);
    }
    return Table;
}();

/**
 * @brief 线性 -> 8-bit sRGB 快速编码(多项式近似; 与精确路径在个别半阶点可能差 1 LSB)
 */
[[nodiscard]] inline uint8_t linearToSrgbByteFast(float LinearChannel) noexcept
{
    if (LinearChannel <= 0.0f) {
        return 0;
    }
    if (LinearChannel >= 1.0f) {
        return 255;
    }
    float const Scaled = fastSrgbEncode(LinearChannel) * 255.0f + 0.5f;
    return static_cast<uint8_t>(Scaled < 255.0f ? Scaled : 255.0f);
}

/**
 * @brief 线性 -> 8-bit sRGB 精确编码(std::pow, 四舍五入)
 */
[[nodiscard]] inline uint8_t linearToSrgbByteExact(float LinearChannel) noexcept
{
    float Encoded;
    if (LinearChannel <= 0.0031308f) {
        Encoded = 12.92f * LinearChannel;
    }
    else {
        Encoded = 1.055f * std::pow(LinearChannel, 1.0f / 2.4f) - 0.055f;
    }
    return static_cast<uint8_t>(std::clamp(std::round(Encoded * 255.0f), 0.0f, 255.0f));
}
/**
 * @brief 线性 Alpha 直接量化(Alpha 是线性量, 不走 gamma 编码)
 */
[[nodiscard]] inline uint8_t linearAlphaToByte(float LinearAlpha) noexcept
{
    return static_cast<uint8_t>(std::clamp(std::round(LinearAlpha * 255.0f), 0.0f, 255.0f));
}
} // namespace detail

struct Color3D;
struct Color4D;
class LinearColor3D;
class LinearColor4D;
class SrgbColor3D;
class SrgbColor4D;

/**
 * @brief 线性空间三维颜色(HDR, 无 Alpha)
 */
class LinearColor3D
{
public:
    using vector_type = Vec3f;
    using value_type = float;

    constexpr LinearColor3D() noexcept : Data {0.0f, 0.0f, 0.0f} {}
    constexpr LinearColor3D(float InR, float InG, float InB) noexcept : Data {InR, InG, InB} {}
    explicit constexpr LinearColor3D(float Gray) noexcept : Data {Gray, Gray, Gray} {}
    explicit constexpr LinearColor3D(vector_type const& Vector) noexcept : Data(Vector) {}
    explicit constexpr LinearColor3D(LinearColor4D const& Color) noexcept;

    // 允许从其它算术类型的 Vector 转换
    template <typename U>
        requires Arithmetic<U>
    explicit constexpr LinearColor3D(Vector<U, 3> const& Vector) noexcept
        : Data {static_cast<float>(Vector.x()),
                static_cast<float>(Vector.y()),
                static_cast<float>(Vector.z())}
    {
    }

    [[nodiscard]] constexpr float r() const noexcept { return Data.x(); }
    [[nodiscard]] constexpr float g() const noexcept { return Data.y(); }
    [[nodiscard]] constexpr float b() const noexcept { return Data.z(); }
    constexpr void setR(float R) noexcept { Data.x() = R; }
    constexpr void setG(float G) noexcept { Data.y() = G; }
    constexpr void setB(float B) noexcept { Data.z() = B; }

    [[nodiscard]] constexpr float operator[](size_t Index) const noexcept { return Data[Index]; }
    constexpr float& operator[](size_t Index) noexcept { return Data[Index]; }

    /**
     * @brief 获取底层向量(用于需要向量运算的场景)
     */
    [[nodiscard]] constexpr vector_type const& asVector() const noexcept { return Data; }

    /**
     * @brief 附加 Alpha 通道构造四维颜色
     * @param Alpha Alpha 值; 默认 1.0
     */
    [[nodiscard]] constexpr LinearColor4D withAlpha(float Alpha = 1.0f) const noexcept;

    constexpr LinearColor3D& operator+=(LinearColor3D const& Rhs) noexcept
    {
        Data += Rhs.Data;
        return *this;
    }
    constexpr LinearColor3D& operator-=(LinearColor3D const& Rhs) noexcept
    {
        Data -= Rhs.Data;
        return *this;
    }
    constexpr LinearColor3D& operator*=(LinearColor3D const& Rhs) noexcept
    {
        Data *= Rhs.Data;
        return *this;
    }
    constexpr LinearColor3D& operator/=(LinearColor3D const& Rhs) noexcept
    {
        Data /= Rhs.Data;
        return *this;
    }
    constexpr LinearColor3D& operator*=(float Scalar) noexcept
    {
        Data *= Scalar;
        return *this;
    }
    constexpr LinearColor3D& operator/=(float Scalar) noexcept
    {
        Data /= Scalar;
        return *this;
    }

    constexpr LinearColor3D operator-() const noexcept
    {
        return LinearColor3D(-Data);
    }

    friend constexpr LinearColor3D operator+(LinearColor3D Lhs, LinearColor3D const& Rhs) noexcept
    {
        return Lhs += Rhs;
    }
    friend constexpr LinearColor3D operator-(LinearColor3D Lhs, LinearColor3D const& Rhs) noexcept
    {
        return Lhs -= Rhs;
    }
    friend constexpr LinearColor3D operator*(LinearColor3D Lhs, LinearColor3D const& Rhs) noexcept
    {
        return Lhs *= Rhs;
    }
    friend constexpr LinearColor3D operator/(LinearColor3D Lhs, LinearColor3D const& Rhs) noexcept
    {
        return Lhs /= Rhs;
    }
    friend constexpr LinearColor3D operator*(LinearColor3D Lhs, float Rhs) noexcept
    {
        return Lhs *= Rhs;
    }
    friend constexpr LinearColor3D operator*(float Lhs, LinearColor3D Rhs) noexcept
    {
        return Rhs *= Lhs;
    }
    friend constexpr LinearColor3D operator/(LinearColor3D Lhs, float Rhs) noexcept
    {
        return Lhs /= Rhs;
    }

    friend constexpr bool operator==(LinearColor3D const& Lhs, LinearColor3D const& Rhs) noexcept
    {
        return Lhs.Data == Rhs.Data;
    }

    /**
     * @brief 从 RGBE(Radiance HDR)格式解码
     * @param RGBE 4 字节 RGBE 数据(R, G, B, Exponent)
     * @return 线性 HDR 颜色
     * @note 解码系数 /256(而非 /255): 与本模块编码器构成精确往返
     */
    static LinearColor3D fromRgbe(uint8_t const RGBE[4]) noexcept
    {
        if (RGBE[3] == 0) {
            return zero();
        }
        float const Scale = std::ldexp(1.0f, static_cast<int>(RGBE[3]) - 128);
        return LinearColor3D(
            static_cast<float>(RGBE[0]) * Scale,
            static_cast<float>(RGBE[1]) * Scale,
            static_cast<float>(RGBE[2]) * Scale) / 256.0f;
    }

    /**
     * @brief 编码为 RGBE(Radiance HDR)格式
     * @param OutRGBE 输出 4 字节数组
     * @note 非有限输入(NaN/Inf)编码为零; 指数溢出饱和到 255
     */
    void toRgbe(uint8_t OutRGBE[4]) const noexcept
    {
        float const MaxChannel = std::max({r(), g(), b()});
        if (!std::isfinite(MaxChannel) || MaxChannel < 1e-32f) {
            OutRGBE[0] = OutRGBE[1] = OutRGBE[2] = OutRGBE[3] = 0;
            return;
        }
        int Exponent = 0;
        float const Scale = std::frexp(MaxChannel, &Exponent) * 256.0f / MaxChannel;
        OutRGBE[0] = static_cast<uint8_t>(std::clamp(r() * Scale, 0.0f, 255.0f));
        OutRGBE[1] = static_cast<uint8_t>(std::clamp(g() * Scale, 0.0f, 255.0f));
        OutRGBE[2] = static_cast<uint8_t>(std::clamp(b() * Scale, 0.0f, 255.0f));
        OutRGBE[3] = static_cast<uint8_t>(std::clamp(Exponent + 128, 0, 255));
    }

    /**
     * @brief 从十六进制字符串构造(支持 #RGB / #RRGGBB / RGB / RRGGBB, 大小写不敏感)
     * @param Hex 十六进制字符串
     * @return 线性颜色(输入被解释为 sRGB 编码, 返回线性值)
     * @note 非法输入(长度不符或含非十六进制字符)返回黑色
     */
    static LinearColor3D fromHex(std::string_view Hex)
    {
        std::string_view Trimmed = Hex;
        if (Trimmed.starts_with('#')) {
            Trimmed.remove_prefix(1);
        }

        uint32_t Packed = 0;
        if (Trimmed.size() == 3) {
            if (!detail::isHexChar(Trimmed[0]) || !detail::isHexChar(Trimmed[1]) || !detail::isHexChar(Trimmed[2])) {
                return black();
            }
            uint8_t const R = detail::hexNibble(Trimmed[0]);
            uint8_t const G = detail::hexNibble(Trimmed[1]);
            uint8_t const B = detail::hexNibble(Trimmed[2]);
            Packed = (static_cast<uint32_t>(R) << 20) | (static_cast<uint32_t>(R) << 16)
                   | (static_cast<uint32_t>(G) << 12) | (static_cast<uint32_t>(G) << 8)
                   | (static_cast<uint32_t>(B) << 4) | static_cast<uint32_t>(B);
        }
        else if (Trimmed.size() == 6) {
            auto const Result = std::from_chars(Trimmed.data(), Trimmed.data() + Trimmed.size(), Packed, 16);
            if (Result.ec != std::errc {}) {
                return black();
            }
        }
        else {
            return black();
        }

        uint8_t const R = static_cast<uint8_t>((Packed >> 16) & 0xFF);
        uint8_t const G = static_cast<uint8_t>((Packed >> 8) & 0xFF);
        uint8_t const B = static_cast<uint8_t>(Packed & 0xFF);
        return fromByteSrgb(R, G, B);
    }

    /**
     * @brief 从 8-bit sRGB 分量构造线性颜色(256 项查找表, 逐位精确)
     * @param R 8-bit sRGB 红分量
     * @param G 8-bit sRGB 绿分量
     * @param B 8-bit sRGB 蓝分量
     */
    static LinearColor3D fromByteSrgb(uint8_t R, uint8_t G, uint8_t B) noexcept
    {
        return LinearColor3D(
            detail::SrgbByteToLinearTable[R],
            detail::SrgbByteToLinearTable[G],
            detail::SrgbByteToLinearTable[B]);
    }

    /**
     * @brief 相对亮度(Rec.709 系数)
     */
    [[nodiscard]] constexpr float luminance() const noexcept
    {
        return 0.212671f * r() + 0.715160f * g() + 0.072169f * b();
    }

    /**
     * @brief 最大通道值(曝光/色调映射常用)
     */
    [[nodiscard]] constexpr float maxChannel() const noexcept
    {
        return std::max({r(), g(), b()});
    }

    /**
     * @brief 判断是否为黑色(考虑浮点误差)
     * @param Eps 误差阈值; 默认 1e-6
     */
    [[nodiscard]] bool isBlack(float Eps = 1e-6f) const noexcept
    {
        return Data.lengthSquared() <= Eps * Eps;
    }

    /**
     * @brief 逐分量钳位
     * @param MinValue 下界; 默认 0
     * @param MaxValue 上界; 默认正无穷
     */
    [[nodiscard]] LinearColor3D clamp(float MinValue = 0.0f, float MaxValue = Infinity<float>) const noexcept
    {
        return LinearColor3D(
            std::clamp(r(), MinValue, MaxValue),
            std::clamp(g(), MinValue, MaxValue),
            std::clamp(b(), MinValue, MaxValue));
    }

    /**
     * @brief 简单幂律伽马校正
     * @param Gamma 伽马值; 默认 2.2
     */
    [[nodiscard]] LinearColor3D gammaCorrect(float Gamma = 2.2f) const noexcept
    {
        float const Inverse = 1.0f / Gamma;
        return LinearColor3D(std::pow(r(), Inverse), std::pow(g(), Inverse), std::pow(b(), Inverse));
    }

    /**
     * @brief 线性 RGB -> sRGB 编码(精确, 标准公式)
     */
    [[nodiscard]] SrgbColor3D toSrgb() const noexcept;

    /**
     * @brief 线性 RGB -> sRGB 编码(快速多项式近似, 绝对误差 < 2e-5)
     */
    [[nodiscard]] SrgbColor3D toSrgbFast() const noexcept;

    /**
     * @brief ACES 电影色调映射(Narkowicz 拟合)
     */
    [[nodiscard]] LinearColor3D aces() const noexcept
    {
        auto curve = [](float Channel) {
            float const A = 2.51f;
            float const B = 0.03f;
            float const C = 2.43f;
            float const D = 0.59f;
            float const E = 0.14f;
            return (Channel * (A * Channel + B)) / (Channel * (C * Channel + D) + E);
        };
        return LinearColor3D(curve(r()), curve(g()), curve(b())).clamp();
    }

    /**
     * @brief AgX 显示变换(Troy Sobotka, 基于 Filament/Blender 实现)
     * @note 输入输出均为线性 sRGB; 参考 three.js tonemapping_pars_fragment.glsl.js
     */
    [[nodiscard]] LinearColor3D agx() const noexcept
    {
        auto mulMatrix = [](float R, float G, float B,
                            float M00, float M01, float M02,
                            float M10, float M11, float M12,
                            float M20, float M21, float M22) {
            return LinearColor3D(
                M00 * R + M01 * G + M02 * B,
                M10 * R + M11 * G + M12 * B,
                M20 * R + M21 * G + M22 * B);
        };

        auto contrastApprox = [](float Channel) noexcept {
            float const X2 = Channel * Channel;
            float const X4 = X2 * X2;
            return 15.5f * X4 * X2
                 - 40.14f * X4 * Channel
                 + 31.96f * X4
                 - 6.868f * X2 * Channel
                 + 0.4298f * X2
                 + 0.1191f * Channel
                 - 0.00232f;
        };

        constexpr float MinEv = -12.47393f;
        constexpr float MaxEv = 4.026069f;

        // 线性 sRGB -> Rec.2020
        LinearColor3D Color = mulMatrix(r(), g(), b(),
            0.6274f, 0.0691f, 0.0164f,
            0.3293f, 0.9195f, 0.0880f,
            0.0433f, 0.0113f, 0.8956f);

        // AgX inset 矩阵
        Color = mulMatrix(Color.r(), Color.g(), Color.b(),
            0.856627153315983f, 0.137318972929847f, 0.11189821299995f,
            0.0951212405381588f, 0.761241990602591f, 0.0767994186031903f,
            0.0482516061458583f, 0.101439036467562f, 0.811302368396859f);

        // log2 编码 + sigmoid
        auto sigmoid = [&](float Channel) {
            Channel = std::log2(std::max(Channel, 1e-10f));
            Channel = std::clamp((Channel - MinEv) / (MaxEv - MinEv), 0.0f, 1.0f);
            return contrastApprox(Channel);
        };
        Color = LinearColor3D(sigmoid(Color.r()), sigmoid(Color.g()), sigmoid(Color.b()));

        // AgX outset 矩阵
        Color = mulMatrix(Color.r(), Color.g(), Color.b(),
            1.1271005818144368f, -0.1413297634984383f, -0.14132976349843826f,
            -0.11060664309660323f, 1.157823702216272f, -0.11060664309660294f,
            -0.016493938717834573f, -0.016493938717834257f, 1.2519364065950405f);

        // 线性化
        auto linearize = [](float Channel) {
            return std::pow(std::max(Channel, 0.0f), 2.2f);
        };
        Color = LinearColor3D(linearize(Color.r()), linearize(Color.g()), linearize(Color.b()));

        // Rec.2020 -> 线性 sRGB
        Color = mulMatrix(Color.r(), Color.g(), Color.b(),
            1.6605f, -0.1246f, -0.0182f,
            -0.5876f, 1.1329f, -0.1006f,
            -0.0728f, -0.0083f, 1.1187f);

        return Color.clamp();
    }

    /**
     * @brief 电影色调映射曲线(Duiker 风格)
     */
    [[nodiscard]] LinearColor3D filmic() const noexcept
    {
        auto curve = [](float Channel) noexcept {
            float const A = 0.22f; // Shoulder strength
            float const B = 0.30f; // Linear strength
            float const C = 0.10f; // Linear angle
            float const D = 0.20f; // Toe strength
            float const E = 0.01f; // Toe numerator
            float const F = 0.30f; // Toe denominator
            return ((Channel * (A * Channel + C * B) + D * E)
                    / (Channel * (A * Channel + B) + D * F)) - E / F;
        };
        LinearColor3D const Mapped(curve(r()), curve(g()), curve(b()));
        float const WhiteScale = 1.0f / curve(11.2f);
        return Mapped * WhiteScale;
    }

    /**
     * @brief Reinhard 色调映射
     */
    [[nodiscard]] LinearColor3D reinhard() const noexcept
    {
        return LinearColor3D(
            r() / (1.0f + r()),
            g() / (1.0f + g()),
            b() / (1.0f + b()));
    }

    /**
     * @brief 调整饱和度
     * @param Factor 0.0 = 灰度, 1.0 = 原图, >1.0 = 增强
     */
    [[nodiscard]] LinearColor3D saturate(float Factor) const noexcept
    {
        float const Luminance = luminance();
        return LinearColor3D(
            std::lerp(Luminance, r(), Factor),
            std::lerp(Luminance, g(), Factor),
            std::lerp(Luminance, b(), Factor));
    }

    /**
     * @brief 生成随机但视觉舒适的线性颜色(HSV 空间生成)
     */
    static LinearColor3D makeRandomColor()
    {
        static thread_local std::mt19937 Generator(std::random_device {}());
        static std::uniform_real_distribution<float> Distribution(0.0f, 1.0f);

        float const Hue = Distribution(Generator);
        float const Saturation = 0.5f + 0.5f * Distribution(Generator);
        float const Value = 0.6f + 0.4f * Distribution(Generator);
        return fromHsv(Hue * 360.0f, Saturation, Value);
    }

    /**
     * @brief 根据标量值在红-绿之间插值
     * @param Scalar 0 = 红, 1 = 绿
     */
    [[nodiscard]] static constexpr LinearColor3D makeRedToGreenColor(float Scalar) noexcept
    {
        Scalar = std::clamp(Scalar, 0.0f, 1.0f);
        return LinearColor3D(1.0f - Scalar, Scalar, 0.0f);
    }

    /**
     * @brief 从黑体辐射色温(开尔文)转换为 RGB 色度
     * @param Temp 色温(K), 典型范围 1000 ~ 40000
     * @return 线性 RGB 颜色(未经亮度归一化)
     * @note 使用 Tanner Helland 的经典算法
     */
    static LinearColor3D makeFromColorTemperature(float Temp)
    {
        Temp = std::clamp(Temp, 1000.0f, 40000.0f) / 100.0f;

        float R;
        float G;
        float B;

        if (Temp <= 66.0f) {
            R = 1.0f;
        } else {
            R = 1.29293618606f * std::pow(Temp - 60.0f, -0.1332047592f);
            R = std::clamp(R, 0.0f, 1.0f);
        }

        if (Temp <= 66.0f) {
            G = 0.39008157876f * std::log(Temp) - 0.63184144378f;
            G = std::clamp(G, 0.0f, 1.0f);
        } else {
            G = 1.1298908609f * std::pow(Temp - 60.0f, -0.0755148492f);
            G = std::clamp(G, 0.0f, 1.0f);
        }

        if (Temp >= 66.0f) {
            B = 1.0f;
        } else if (Temp <= 19.0f) {
            B = 0.0f;
        } else {
            B = 0.54320678911f * std::log(Temp - 10.0f) - 1.19625408914f;
            B = std::clamp(B, 0.0f, 1.0f);
        }

        return LinearColor3D(R, G, B);
    }

    /**
     * @brief 预乘 Alpha(用于合成)
     * @param Alpha Alpha 值
     */
    [[nodiscard]] LinearColor3D premultiply(float Alpha) const noexcept
    {
        return *this * Alpha;
    }

    /**
     * @brief 从 HSV 构造线性 RGB
     * @param Hue 色相 [0, 360)
     * @param Saturation 饱和度 [0, 1]
     * @param Value 明度 [0, 1]
     */
    static LinearColor3D fromHsv(float Hue, float Saturation, float Value)
    {
        Hue = std::fmod(Hue, 360.0f);
        if (Hue < 0.0f) {
            Hue += 360.0f;
        }
        Hue /= 60.0f;

        int const Sector = static_cast<int>(Hue);
        float const Fraction = Hue - Sector;
        float const P = Value * (1.0f - Saturation);
        float const Q = Value * (1.0f - Saturation * Fraction);
        float const T = Value * (1.0f - Saturation * (1.0f - Fraction));

        switch (Sector) {
            case 0:  return LinearColor3D(Value, T, P);
            case 1:  return LinearColor3D(Q, Value, P);
            case 2:  return LinearColor3D(P, Value, T);
            case 3:  return LinearColor3D(P, Q, Value);
            case 4:  return LinearColor3D(T, P, Value);
            default: return LinearColor3D(Value, P, Q);
        }
    }

    /**
     * @brief 转换为 HSV 表示
     * @param Hue 输出色相 [0, 360)
     * @param Saturation 输出饱和度 [0, 1]
     * @param Value 输出明度 [0, 1]
     */
    void toHsv(float& Hue, float& Saturation, float& Value) const
    {
        float const MinChannel = std::min({r(), g(), b()});
        float const MaxChannel = std::max({r(), g(), b()});
        float const Delta = MaxChannel - MinChannel;

        Value = MaxChannel;
        if (MaxChannel == 0.0f) {
            Saturation = 0.0f;
            Hue = 0.0f;
            return;
        }
        Saturation = Delta / MaxChannel;

        if (Delta == 0.0f) {
            Hue = 0.0f;
        } else if (MaxChannel == r()) {
            Hue = 60.0f * std::fmod((g() - b()) / Delta, 6.0f);
        } else if (MaxChannel == g()) {
            Hue = 60.0f * ((b() - r()) / Delta + 2.0f);
        } else {
            Hue = 60.0f * ((r() - g()) / Delta + 4.0f);
        }
        if (Hue < 0.0f) {
            Hue += 360.0f;
        }
    }

    /**
     * @brief 格式化为 "(r=..., g=..., b=...)" 字符串
     * @param Precision 小数位数; 默认 3
     */
    [[nodiscard]] std::string toString(int Precision = 3) const
    {
        return std::format("(r={:.{}f}, g={:.{}f}, b={:.{}f})", r(), Precision, g(), Precision, b(), Precision);
    }

    /**
     * @brief 量化: 线性值 -> sRGB -> 8-bit -> 回线性(产生舍入误差)
     */
    [[nodiscard]] LinearColor3D quantize() const;

    // ---------- 常用静态工厂 ----------
    static constexpr LinearColor3D zero() noexcept { return LinearColor3D(0.0f); }
    static constexpr LinearColor3D one() noexcept { return LinearColor3D(1.0f); }
    static constexpr LinearColor3D black() noexcept { return zero(); }
    static constexpr LinearColor3D white() noexcept { return one(); }
    static constexpr LinearColor3D red() noexcept { return LinearColor3D(1.0f, 0.0f, 0.0f); }
    static constexpr LinearColor3D green() noexcept { return LinearColor3D(0.0f, 1.0f, 0.0f); }
    static constexpr LinearColor3D blue() noexcept { return LinearColor3D(0.0f, 0.0f, 1.0f); }
    static constexpr LinearColor3D yellow() noexcept { return LinearColor3D(1.0f, 1.0f, 0.0f); }
    static constexpr LinearColor3D cyan() noexcept { return LinearColor3D(0.0f, 1.0f, 1.0f); }
    static constexpr LinearColor3D magenta() noexcept { return LinearColor3D(1.0f, 0.0f, 1.0f); }

private:
    vector_type Data;
};

/**
 * @brief 线性空间四维颜色(HDR, 含 Alpha)
 * @note Alpha 语义为 (r, g, b, a); 存储为直通(非预乘)Alpha
 */
class LinearColor4D
{
public:
    using vector_type = Vec4f;
    using value_type = float;

    constexpr LinearColor4D() noexcept : Data {0.0f, 0.0f, 0.0f, 1.0f} {}
    constexpr LinearColor4D(float InR, float InG, float InB, float InA = 1.0f) noexcept
        : Data {InR, InG, InB, InA}
    {
    }
    explicit constexpr LinearColor4D(float Gray, float InA = 1.0f) noexcept
        : Data {Gray, Gray, Gray, InA}
    {
    }
    explicit constexpr LinearColor4D(vector_type const& Vector) noexcept : Data(Vector) {}

    // 从三维颜色构造(Alpha 默认 1)
    explicit constexpr LinearColor4D(LinearColor3D const& Color, float InA = 1.0f) noexcept
        : Data {Color.r(), Color.g(), Color.b(), InA}
    {
    }

    // 允许从其它算术类型的 Vector 转换
    template <typename U>
        requires Arithmetic<U>
    explicit constexpr LinearColor4D(Vector<U, 4> const& Vector) noexcept
        : Data {static_cast<float>(Vector.x()),
                static_cast<float>(Vector.y()),
                static_cast<float>(Vector.z()),
                static_cast<float>(Vector.w())}
    {
    }

    /**
     * @brief 从十六进制字符串构造(支持 #RGBA / #RRGGBBAA / RGBA / RRGGBBAA / #RRGGBB, 大小写不敏感)
     * @param Hex 十六进制字符串
     * @return 线性颜色(输入为 sRGB 编码)
     * @note 非法输入(长度不符或含非十六进制字符)返回黑色(不透明)
     */
    static LinearColor4D fromHex(std::string_view Hex)
    {
        std::string_view Trimmed = Hex;
        if (Trimmed.starts_with('#')) {
            Trimmed.remove_prefix(1);
        }

        uint32_t Packed = 0;
        uint8_t Alpha = 255;

        if (Trimmed.size() == 4) {
            if (!detail::isHexChar(Trimmed[0]) || !detail::isHexChar(Trimmed[1])
                || !detail::isHexChar(Trimmed[2]) || !detail::isHexChar(Trimmed[3])) {
                return black();
            }
            uint8_t const R = detail::hexNibble(Trimmed[0]);
            uint8_t const G = detail::hexNibble(Trimmed[1]);
            uint8_t const B = detail::hexNibble(Trimmed[2]);
            uint8_t const A = detail::hexNibble(Trimmed[3]);
            Alpha = static_cast<uint8_t>((A << 4) | A);
            Packed = (static_cast<uint32_t>(R) << 20) | (static_cast<uint32_t>(R) << 16)
                   | (static_cast<uint32_t>(G) << 12) | (static_cast<uint32_t>(G) << 8)
                   | (static_cast<uint32_t>(B) << 4) | static_cast<uint32_t>(B);
        }
        else if (Trimmed.size() == 8) {
            auto const Result = std::from_chars(Trimmed.data(), Trimmed.data() + Trimmed.size(), Packed, 16);
            if (Result.ec == std::errc {}) {
                Alpha = static_cast<uint8_t>(Packed & 0xFF);
                Packed >>= 8;
            }
            else {
                return black();
            }
        }
        else if (Trimmed.size() == 6) {
            auto const Result = std::from_chars(Trimmed.data(), Trimmed.data() + Trimmed.size(), Packed, 16);
            if (Result.ec != std::errc {}) {
                return black();
            }
        }
        else {
            return black();
        }

        uint8_t const R = static_cast<uint8_t>((Packed >> 16) & 0xFF);
        uint8_t const G = static_cast<uint8_t>((Packed >> 8) & 0xFF);
        uint8_t const B = static_cast<uint8_t>(Packed & 0xFF);
        return LinearColor4D(LinearColor3D::fromByteSrgb(R, G, B), Alpha / 255.0f);
    }

    [[nodiscard]] constexpr float r() const noexcept { return Data.x(); }
    [[nodiscard]] constexpr float g() const noexcept { return Data.y(); }
    [[nodiscard]] constexpr float b() const noexcept { return Data.z(); }
    [[nodiscard]] constexpr float a() const noexcept { return Data.w(); }

    constexpr void setR(float R) noexcept { Data.x() = R; }
    constexpr void setG(float G) noexcept { Data.y() = G; }
    constexpr void setB(float B) noexcept { Data.z() = B; }
    constexpr void setA(float A) noexcept { Data.w() = A; }

    [[nodiscard]] constexpr float operator[](size_t Index) const noexcept { return Data[Index]; }
    constexpr float& operator[](size_t Index) noexcept { return Data[Index]; }

    /**
     * @brief 提取 RGB 部分(丢弃 Alpha)
     */
    [[nodiscard]] constexpr LinearColor3D toColor3d() const noexcept
    {
        return LinearColor3D {r(), g(), b()};
    }

    /**
     * @brief 获取底层向量
     */
    [[nodiscard]] constexpr vector_type const& asVector() const noexcept { return Data; }

    constexpr LinearColor4D& operator+=(LinearColor4D const& Rhs) noexcept
    {
        Data += Rhs.Data;
        return *this;
    }
    constexpr LinearColor4D& operator-=(LinearColor4D const& Rhs) noexcept
    {
        Data -= Rhs.Data;
        return *this;
    }
    constexpr LinearColor4D& operator*=(LinearColor4D const& Rhs) noexcept
    {
        Data *= Rhs.Data;
        return *this;
    }
    constexpr LinearColor4D& operator/=(LinearColor4D const& Rhs) noexcept
    {
        Data /= Rhs.Data;
        return *this;
    }
    constexpr LinearColor4D& operator*=(float Scalar) noexcept
    {
        Data *= Scalar;
        return *this;
    }
    constexpr LinearColor4D& operator/=(float Scalar) noexcept
    {
        Data /= Scalar;
        return *this;
    }

    constexpr LinearColor4D operator-() const noexcept
    {
        return LinearColor4D(-Data);
    }

    friend constexpr LinearColor4D operator+(LinearColor4D Lhs, LinearColor4D const& Rhs) noexcept
    {
        return Lhs += Rhs;
    }
    friend constexpr LinearColor4D operator-(LinearColor4D Lhs, LinearColor4D const& Rhs) noexcept
    {
        return Lhs -= Rhs;
    }
    friend constexpr LinearColor4D operator*(LinearColor4D Lhs, LinearColor4D const& Rhs) noexcept
    {
        return Lhs *= Rhs;
    }
    friend constexpr LinearColor4D operator/(LinearColor4D Lhs, LinearColor4D const& Rhs) noexcept
    {
        return Lhs /= Rhs;
    }
    friend constexpr LinearColor4D operator*(LinearColor4D Lhs, float Rhs) noexcept
    {
        return Lhs *= Rhs;
    }
    friend constexpr LinearColor4D operator*(float Lhs, LinearColor4D Rhs) noexcept
    {
        return Rhs *= Lhs;
    }
    friend constexpr LinearColor4D operator/(LinearColor4D Lhs, float Rhs) noexcept
    {
        return Lhs /= Rhs;
    }

    friend constexpr bool operator==(LinearColor4D const& Lhs, LinearColor4D const& Rhs) noexcept
    {
        return Lhs.Data == Rhs.Data;
    }

    /**
     * @brief 计算 RGB 部分相对亮度(忽略 Alpha)
     */
    [[nodiscard]] constexpr float luminance() const noexcept
    {
        return toColor3d().luminance();
    }

    /**
     * @brief 判断 RGB 是否为黑色(考虑浮点误差)
     */
    [[nodiscard]] constexpr bool isBlack(float Eps = 1e-6f) const noexcept
    {
        return toColor3d().isBlack(Eps);
    }

    /**
     * @brief 逐分量钳位(含 Alpha)
     */
    [[nodiscard]] constexpr LinearColor4D clamp(float MinValue = 0.0f, float MaxValue = Infinity<float>) const noexcept
    {
        return LinearColor4D(
            std::clamp(r(), MinValue, MaxValue),
            std::clamp(g(), MinValue, MaxValue),
            std::clamp(b(), MinValue, MaxValue),
            std::clamp(a(), MinValue, MaxValue));
    }

    /**
     * @brief 简单幂律伽马校正(仅 RGB, Alpha 不变)
     */
    [[nodiscard]] LinearColor4D gammaCorrect(float Gamma = 2.2f) const noexcept
    {
        return LinearColor4D(toColor3d().gammaCorrect(Gamma), a());
    }

    /**
     * @brief RGB 部分线性 -> sRGB 编码(精确), Alpha 不变
     */
    [[nodiscard]] SrgbColor4D toSrgb() const noexcept;

    /**
     * @brief RGB 部分线性 -> sRGB 编码(快速近似), Alpha 不变
     */
    [[nodiscard]] SrgbColor4D toSrgbFast() const noexcept;

    /**
     * @brief ACES 色调映射(仅 RGB, Alpha 不变)
     */
    [[nodiscard]] LinearColor4D aces() const noexcept
    {
        return LinearColor4D(toColor3d().aces(), a());
    }

    /**
     * @brief Reinhard 色调映射(仅 RGB, Alpha 不变)
     */
    [[nodiscard]] LinearColor4D reinhard() const noexcept
    {
        return LinearColor4D(toColor3d().reinhard(), a());
    }

    /**
     * @brief 调整 RGB 饱和度, Alpha 不变
     */
    [[nodiscard]] LinearColor4D saturate(float Factor) const noexcept
    {
        return LinearColor4D(toColor3d().saturate(Factor), a());
    }

    /**
     * @brief 预乘 Alpha 副本(RGB 乘以 A, Alpha 不变)
     */
    [[nodiscard]] constexpr LinearColor4D premultipliedAlpha() const noexcept
    {
        return LinearColor4D(r() * a(), g() * a(), b() * a(), a());
    }

    /**
     * @brief 反预乘 Alpha 副本(RGB 除以 A, Alpha 不变)
     * @note a == 0 时 RGB 归零
     */
    [[nodiscard]] constexpr LinearColor4D unpremultipliedAlpha() const noexcept
    {
        float const InverseAlpha = (a() != 0.0f) ? 1.0f / a() : 0.0f;
        return LinearColor4D(r() * InverseAlpha, g() * InverseAlpha, b() * InverseAlpha, a());
    }

    /**
     * @brief Alpha 混合(Over 操作, 非预乘输入)
     * @param Background 背景颜色
     * @return 结果 = 前景 * 前景Alpha + 背景 * (1 - 前景Alpha)
     */
    [[nodiscard]] constexpr LinearColor4D over(LinearColor4D const& Background) const noexcept
    {
        float const Alpha = a();
        float const InverseAlpha = 1.0f - Alpha;
        return LinearColor4D(
            r() * Alpha + Background.r() * InverseAlpha,
            g() * Alpha + Background.g() * InverseAlpha,
            b() * Alpha + Background.b() * InverseAlpha,
            Alpha + Background.a() * InverseAlpha);
    }

    /**
     * @brief 生成随机颜色(带透明度)
     * @param RandomAlpha 是否随机透明度; 默认固定 1.0
     */
    static LinearColor4D makeRandomColor(bool RandomAlpha = false)
    {
        LinearColor3D const Rgb = LinearColor3D::makeRandomColor();
        float Alpha = 1.0f;
        if (RandomAlpha) {
            static thread_local std::mt19937 Generator(std::random_device {}());
            static std::uniform_real_distribution<float> Distribution(0.0f, 1.0f);
            Alpha = Distribution(Generator);
        }
        return LinearColor4D(Rgb, Alpha);
    }

    /**
     * @brief 根据标量值在红-绿之间插值, 带透明度
     */
    [[nodiscard]] static constexpr LinearColor4D makeRedToGreenColor(float Scalar, float Alpha = 1.0f) noexcept
    {
        return LinearColor4D(LinearColor3D::makeRedToGreenColor(Scalar), Alpha);
    }

    /**
     * @brief 从色温构造颜色(带透明度)
     */
    static LinearColor4D makeFromColorTemperature(float Temp, float Alpha = 1.0f)
    {
        return LinearColor4D(LinearColor3D::makeFromColorTemperature(Temp), Alpha);
    }

    /**
     * @brief 从 RGBE 构造(Alpha 固定 1.0)
     */
    static LinearColor4D fromRgbe(uint8_t const RGBE[4]) noexcept
    {
        return LinearColor4D(LinearColor3D::fromRgbe(RGBE), 1.0f);
    }

    /**
     * @brief 编码为 RGBE(忽略 Alpha)
     */
    void toRgbe(uint8_t OutRGBE[4]) const noexcept
    {
        toColor3d().toRgbe(OutRGBE);
    }

    /**
     * @brief 格式化为 "(r=..., g=..., b=..., a=...)" 字符串
     */
    [[nodiscard]] std::string toString(int Precision = 3) const
    {
        return std::format("(r={:.{}f}, g={:.{}f}, b={:.{}f}, a={:.{}f})",
            r(), Precision, g(), Precision, b(), Precision, a(), Precision);
    }

    // ---------- 静态工厂 ----------
    static constexpr LinearColor4D zero() noexcept { return LinearColor4D(0.0f, 0.0f, 0.0f, 0.0f); }
    static constexpr LinearColor4D one() noexcept { return LinearColor4D(1.0f, 1.0f, 1.0f, 1.0f); }
    static constexpr LinearColor4D black() noexcept { return LinearColor4D(0.0f, 0.0f, 0.0f, 1.0f); }
    static constexpr LinearColor4D white() noexcept { return LinearColor4D(1.0f, 1.0f, 1.0f, 1.0f); }
    static constexpr LinearColor4D transparent() noexcept { return LinearColor4D(0.0f, 0.0f, 0.0f, 0.0f); }
    static constexpr LinearColor4D red(float Alpha = 1.0f) noexcept { return LinearColor4D(1.0f, 0.0f, 0.0f, Alpha); }
    static constexpr LinearColor4D green(float Alpha = 1.0f) noexcept { return LinearColor4D(0.0f, 1.0f, 0.0f, Alpha); }
    static constexpr LinearColor4D blue(float Alpha = 1.0f) noexcept { return LinearColor4D(0.0f, 0.0f, 1.0f, Alpha); }
    static constexpr LinearColor4D yellow(float Alpha = 1.0f) noexcept { return LinearColor4D(1.0f, 1.0f, 0.0f, Alpha); }
    static constexpr LinearColor4D cyan(float Alpha = 1.0f) noexcept { return LinearColor4D(0.0f, 1.0f, 1.0f, Alpha); }
    static constexpr LinearColor4D magenta(float Alpha = 1.0f) noexcept { return LinearColor4D(1.0f, 0.0f, 1.0f, Alpha); }

private:
    vector_type Data;
};

/**
 * @brief sRGB 编码空间的三维浮点颜色(显示域)
 * @note 与 LinearColor3D 显式互转; 运算应在线性域进行, 本类型只做承载与转换
 */
class SrgbColor3D
{
public:
    using vector_type = Vec3f;

    constexpr SrgbColor3D() noexcept : Data {0.0f, 0.0f, 0.0f} {}
    constexpr SrgbColor3D(float InR, float InG, float InB) noexcept : Data {InR, InG, InB} {}

    /**
     * @brief 从线性颜色精确编码(std::pow)
     */
    explicit SrgbColor3D(LinearColor3D const& Linear) noexcept
    {
        auto linearToSrgb = [](float Channel) {
            if (Channel <= 0.0031308f) {
                return 12.92f * Channel;
            }
            return 1.055f * std::pow(Channel, 1.0f / 2.4f) - 0.055f;
        };
        Data = vector_type(linearToSrgb(Linear.r()), linearToSrgb(Linear.g()), linearToSrgb(Linear.b()));
    }

    /**
     * @brief 从线性颜色快速编码(多项式近似, 绝对误差 < 2e-5)
     */
    [[nodiscard]] static SrgbColor3D fromLinearFast(LinearColor3D const& Linear) noexcept
    {
        return SrgbColor3D(
            Linear.r() <= 0.0031308f ? 12.92f * Linear.r() : fastSrgbEncode(Linear.r()),
            Linear.g() <= 0.0031308f ? 12.92f * Linear.g() : fastSrgbEncode(Linear.g()),
            Linear.b() <= 0.0031308f ? 12.92f * Linear.b() : fastSrgbEncode(Linear.b()));
    }

    /**
     * @brief 从 8-bit 分量构造(/255, 仅归一化, 不解码)
     */
    static constexpr SrgbColor3D fromByte(uint8_t R, uint8_t G, uint8_t B) noexcept
    {
        return SrgbColor3D(static_cast<float>(R) / 255.0f, static_cast<float>(G) / 255.0f,
                           static_cast<float>(B) / 255.0f);
    }

    [[nodiscard]] constexpr float r() const noexcept { return Data.x(); }
    [[nodiscard]] constexpr float g() const noexcept { return Data.y(); }
    [[nodiscard]] constexpr float b() const noexcept { return Data.z(); }

    [[nodiscard]] constexpr float operator[](size_t Index) const noexcept { return Data[Index]; }
    [[nodiscard]] constexpr vector_type const& asVector() const noexcept { return Data; }

    /**
     * @brief 解码到线性空间(精确, std::pow)
     */
    [[nodiscard]] LinearColor3D toLinear() const noexcept
    {
        auto srgbToLinear = [](float Channel) {
            if (Channel <= 0.04045f) {
                return Channel / 12.92f;
            }
            return std::pow((Channel + 0.055f) / 1.055f, 2.4f);
        };
        return LinearColor3D(srgbToLinear(r()), srgbToLinear(g()), srgbToLinear(b()));
    }

    /**
     * @brief 解码到线性空间(快速多项式近似, 绝对误差 < 2e-5)
     */
    [[nodiscard]] LinearColor3D toLinearFast() const noexcept
    {
        return LinearColor3D(fastSrgbDecode(r()), fastSrgbDecode(g()), fastSrgbDecode(b()));
    }

    /**
     * @brief 附加 Alpha 通道
     */
    [[nodiscard]] constexpr SrgbColor4D withAlpha(float Alpha = 1.0f) const noexcept;

    [[nodiscard]] constexpr bool operator==(SrgbColor3D const& Other) const noexcept = default;

private:
    vector_type Data;
};

/**
 * @brief sRGB 编码空间的四维浮点颜色(显示域, 含 Alpha)
 */
class SrgbColor4D
{
public:
    using vector_type = Vec4f;

    constexpr SrgbColor4D() noexcept : Data {0.0f, 0.0f, 0.0f, 1.0f} {}
    constexpr SrgbColor4D(float InR, float InG, float InB, float InA = 1.0f) noexcept
        : Data {InR, InG, InB, InA}
    {
    }

    explicit SrgbColor4D(LinearColor4D const& Linear) noexcept
        : SrgbColor4D(SrgbColor3D(Linear.toColor3d()), Linear.a())
    {
    }

    explicit constexpr SrgbColor4D(SrgbColor3D const& Rgb, float InA = 1.0f) noexcept
        : Data {Rgb.r(), Rgb.g(), Rgb.b(), InA}
    {
    }

    [[nodiscard]] static SrgbColor4D fromLinearFast(LinearColor4D const& Linear) noexcept
    {
        return SrgbColor4D(SrgbColor3D::fromLinearFast(Linear.toColor3d()), Linear.a());
    }

    [[nodiscard]] constexpr float r() const noexcept { return Data.x(); }
    [[nodiscard]] constexpr float g() const noexcept { return Data.y(); }
    [[nodiscard]] constexpr float b() const noexcept { return Data.z(); }
    [[nodiscard]] constexpr float a() const noexcept { return Data.w(); }

    [[nodiscard]] constexpr float operator[](size_t Index) const noexcept { return Data[Index]; }
    [[nodiscard]] constexpr vector_type const& asVector() const noexcept { return Data; }

    [[nodiscard]] LinearColor4D toLinear() const noexcept
    {
        return LinearColor4D(SrgbColor3D(r(), g(), b()).toLinear(), a());
    }

    [[nodiscard]] LinearColor4D toLinearFast() const noexcept
    {
        return LinearColor4D(SrgbColor3D(r(), g(), b()).toLinearFast(), a());
    }

    [[nodiscard]] constexpr bool operator==(SrgbColor4D const& Other) const noexcept = default;

private:
    vector_type Data;
};

// ---------- 与 Vector 的互操作 ----------
[[nodiscard]] inline Vec3f toVector(LinearColor3D const& Color) noexcept
{
    return Color.asVector();
}

[[nodiscard]] inline LinearColor3D fromVector(Vec3f const& Vector) noexcept
{
    return LinearColor3D(Vector);
}

[[nodiscard]] inline Vec4f toVector(LinearColor4D const& Color) noexcept
{
    return Color.asVector();
}

[[nodiscard]] inline LinearColor4D fromVector(Vec4f const& Vector) noexcept
{
    return LinearColor4D(Vector);
}

/**
 * @brief 线性颜色近似相等(逐分量相对+绝对混合判据)
 */
[[nodiscard]] inline bool isNearlyEqual(
    LinearColor3D const& Left,
    LinearColor3D const& Right,
    float Tolerance = Tiny) noexcept
{
    return isNearlyEqual(Left.asVector(), Right.asVector(), Tolerance);
}

/**
 * @brief 线性颜色近似相等(4D, 含 Alpha)
 */
[[nodiscard]] inline bool isNearlyEqual(
    LinearColor4D const& Left,
    LinearColor4D const& Right,
    float Tolerance = Tiny) noexcept
{
    return isNearlyEqual(Left.asVector(), Right.asVector(), Tolerance);
}

/**
 * @brief 8-bit 整型 RGB 颜色(隐式 sRGB 编码)
 * @note 内存布局与 uint8_t[3] 兼容, 可直接写入图像缓冲区;
 *       所有运算应通过 toLinear() 转换到 LinearColor3D 进行
 */
struct Color3D
{
    uint8_t R = 0;
    uint8_t G = 0;
    uint8_t B = 0;

    constexpr Color3D() noexcept = default;
    constexpr Color3D(uint8_t InR, uint8_t InG, uint8_t InB) noexcept : R(InR), G(InG), B(InB) {}

    // 从线性浮点颜色构造(精确 sRGB 编码与量化, std::pow)
    explicit Color3D(LinearColor3D const& Linear) noexcept
        : R(detail::linearToSrgbByteExact(Linear.r())),
          G(detail::linearToSrgbByteExact(Linear.g())),
          B(detail::linearToSrgbByteExact(Linear.b()))
    {
    }

    // 从 sRGB 编码浮点颜色构造(仅量化, 不解码再编码)
    explicit Color3D(SrgbColor3D const& Srgb) noexcept
        : R(static_cast<uint8_t>(std::clamp(std::round(Srgb.r() * 255.0f), 0.0f, 255.0f))),
          G(static_cast<uint8_t>(std::clamp(std::round(Srgb.g() * 255.0f), 0.0f, 255.0f))),
          B(static_cast<uint8_t>(std::clamp(std::round(Srgb.b() * 255.0f), 0.0f, 255.0f)))
    {
    }

    /**
     * @brief 从线性颜色快速构造(多项式近似; 与精确路径在个别半阶点可能差 1 LSB)
     * @note 纹理批量转换等吞吐敏感场景使用
     */
    static Color3D fromLinearFast(LinearColor3D const& Linear) noexcept
    {
        return Color3D(detail::linearToSrgbByteFast(Linear.r()),
                       detail::linearToSrgbByteFast(Linear.g()),
                       detail::linearToSrgbByteFast(Linear.b()));
    }

    /**
     * @brief 从十六进制字符串构造
     */
    static Color3D fromHex(std::string_view Hex)
    {
        return Color3D(LinearColor3D::fromHex(Hex));
    }

    /**
     * @brief 转换为线性颜色(256 项查找表, 逐位精确)
     */
    [[nodiscard]] LinearColor3D toLinear() const noexcept
    {
        return LinearColor3D::fromByteSrgb(R, G, B);
    }

    [[nodiscard]] uint8_t const* data() const noexcept { return &R; }
    [[nodiscard]] uint8_t* data() noexcept { return &R; }

    [[nodiscard]] constexpr bool operator==(Color3D const& Other) const noexcept = default;

    /**
     * @brief 格式化为 "(R=..., G=..., B=...)" 字符串
     */
    [[nodiscard]] std::string toString() const
    {
        return std::format("(R={}, G={}, B={})", static_cast<int>(R), static_cast<int>(G), static_cast<int>(B));
    }

    // ---------- 静态工厂 ----------
    static constexpr Color3D black() noexcept { return {0, 0, 0}; }
    static constexpr Color3D white() noexcept { return {255, 255, 255}; }
    static constexpr Color3D red() noexcept { return {255, 0, 0}; }
    static constexpr Color3D green() noexcept { return {0, 255, 0}; }
    static constexpr Color3D blue() noexcept { return {0, 0, 255}; }
    static constexpr Color3D yellow() noexcept { return {255, 255, 0}; }
    static constexpr Color3D cyan() noexcept { return {0, 255, 255}; }
    static constexpr Color3D magenta() noexcept { return {255, 0, 255}; }

    static Color3D makeRandomColor()
    {
        return Color3D(LinearColor3D::makeRandomColor());
    }

    static Color3D makeFromColorTemperature(float Temp)
    {
        return Color3D(LinearColor3D::makeFromColorTemperature(Temp));
    }

    static Color3D makeRedToGreenColor(float Scalar)
    {
        return Color3D(LinearColor3D::makeRedToGreenColor(Scalar));
    }
};

static_assert(sizeof(Color3D) == 3, "Color3D 必须与 uint8_t[3] 内存布局一致");

/**
 * @brief 8-bit 整型 RGBA 颜色(隐式 sRGB 编码)
 * @note 内存布局与 uint8_t[4] 兼容, 适用于纹理像素与帧缓存
 */
struct Color4D
{
    uint8_t R = 0;
    uint8_t G = 0;
    uint8_t B = 0;
    uint8_t A = 255;

    constexpr Color4D() noexcept = default;
    constexpr Color4D(uint8_t InR, uint8_t InG, uint8_t InB, uint8_t InA = 255) noexcept
        : R(InR), G(InG), B(InB), A(InA)
    {
    }

    // 从线性浮点颜色构造(精确 sRGB 编码与量化; Alpha 为线性量直接量化)
    explicit Color4D(LinearColor4D const& Linear) noexcept
        : R(detail::linearToSrgbByteExact(Linear.r())),
          G(detail::linearToSrgbByteExact(Linear.g())),
          B(detail::linearToSrgbByteExact(Linear.b())),
          A(detail::linearAlphaToByte(Linear.a()))
    {
    }

    // 从 sRGB 编码浮点颜色构造(仅量化, 不解码再编码)
    explicit Color4D(SrgbColor4D const& Srgb) noexcept
        : R(static_cast<uint8_t>(std::clamp(std::round(Srgb.r() * 255.0f), 0.0f, 255.0f))),
          G(static_cast<uint8_t>(std::clamp(std::round(Srgb.g() * 255.0f), 0.0f, 255.0f))),
          B(static_cast<uint8_t>(std::clamp(std::round(Srgb.b() * 255.0f), 0.0f, 255.0f))),
          A(static_cast<uint8_t>(std::clamp(std::round(Srgb.a() * 255.0f), 0.0f, 255.0f)))
    {
    }

    // 从 LinearColor3D + Alpha 构造
    explicit Color4D(LinearColor3D const& Rgb, uint8_t InA = 255) noexcept
        : Color4D(LinearColor4D(Rgb, InA / 255.0f))
    {
    }

    /**
     * @brief 从线性颜色快速构造(多项式近似; 与精确路径在个别半阶点可能差 1 LSB)
     */
    static Color4D fromLinearFast(LinearColor4D const& Linear) noexcept
    {
        return Color4D(detail::linearToSrgbByteFast(Linear.r()),
                       detail::linearToSrgbByteFast(Linear.g()),
                       detail::linearToSrgbByteFast(Linear.b()),
                       detail::linearAlphaToByte(Linear.a()));
    }

    /**
     * @brief 从十六进制字符串构造
     */
    static Color4D fromHex(std::string_view Hex)
    {
        return Color4D(LinearColor4D::fromHex(Hex));
    }

    /**
     * @brief 转换为线性颜色(查找表)
     */
    [[nodiscard]] LinearColor4D toLinear() const noexcept
    {
        return LinearColor4D(LinearColor3D::fromByteSrgb(R, G, B), A / 255.0f);
    }

    /**
     * @brief 提取 RGB 部分
     */
    [[nodiscard]] Color3D toColor3d() const noexcept
    {
        return {R, G, B};
    }

    [[nodiscard]] uint8_t const* data() const noexcept { return &R; }
    [[nodiscard]] uint8_t* data() noexcept { return &R; }

    [[nodiscard]] constexpr bool operator==(Color4D const& Other) const noexcept = default;

    /**
     * @brief 打包为 uint32_t
     * @return 0xRRGGBBAA(R 位于最高字节, 与 8 位十六进制形式一致)
     */
    [[nodiscard]] constexpr uint32_t toPackedRgba() const noexcept
    {
        return (static_cast<uint32_t>(R) << 24)
             | (static_cast<uint32_t>(G) << 16)
             | (static_cast<uint32_t>(B) << 8)
             | static_cast<uint32_t>(A);
    }

    /**
     * @brief 格式化为 "(R=..., G=..., B=..., A=...)" 字符串
     */
    [[nodiscard]] std::string toString() const
    {
        return std::format("(R={}, G={}, B={}, A={})",
            static_cast<int>(R), static_cast<int>(G), static_cast<int>(B), static_cast<int>(A));
    }

    // ---------- 静态工厂 ----------
    static constexpr Color4D black() noexcept { return {0, 0, 0, 255}; }
    static constexpr Color4D white() noexcept { return {255, 255, 255, 255}; }
    static constexpr Color4D transparent() noexcept { return {0, 0, 0, 0}; }
    static constexpr Color4D red(uint8_t Alpha = 255) noexcept { return {255, 0, 0, Alpha}; }
    static constexpr Color4D green(uint8_t Alpha = 255) noexcept { return {0, 255, 0, Alpha}; }
    static constexpr Color4D blue(uint8_t Alpha = 255) noexcept { return {0, 0, 255, Alpha}; }
    static constexpr Color4D yellow(uint8_t Alpha = 255) noexcept { return {255, 255, 0, Alpha}; }
    static constexpr Color4D cyan(uint8_t Alpha = 255) noexcept { return {0, 255, 255, Alpha}; }
    static constexpr Color4D magenta(uint8_t Alpha = 255) noexcept { return {255, 0, 255, Alpha}; }

    static Color4D makeRandomColor(bool RandomAlpha = false)
    {
        return Color4D(LinearColor4D::makeRandomColor(RandomAlpha));
    }

    static Color4D makeFromColorTemperature(float Temp, uint8_t Alpha = 255)
    {
        return Color4D(LinearColor4D::makeFromColorTemperature(Temp, Alpha / 255.0f));
    }

    static Color4D makeRedToGreenColor(float Scalar, uint8_t Alpha = 255)
    {
        return Color4D(LinearColor4D::makeRedToGreenColor(Scalar, Alpha / 255.0f));
    }
};

static_assert(sizeof(Color4D) == 4, "Color4D 必须与 uint8_t[4] 内存布局一致");

// ---------- 批量转换(纹理/图像吞吐敏感路径) ----------

/**
 * @brief 批量: 线性 float -> 8-bit sRGB(快速多项式路径, 每像素 3 通道)
 */
inline void linearToSrgbBytesBatch(LinearColor3D const* Source, Color3D* Destination, size_t Count) noexcept
{
    for (size_t Index = 0; Index < Count; ++Index) {
        Destination[Index] = Color3D::fromLinearFast(Source[Index]);
    }
}

/**
 * @brief 批量: 线性 float RGBA -> 8-bit sRGB(快速多项式路径)
 */
inline void linearToSrgbBytesBatch(LinearColor4D const* Source, Color4D* Destination, size_t Count) noexcept
{
    for (size_t Index = 0; Index < Count; ++Index) {
        Destination[Index] = Color4D::fromLinearFast(Source[Index]);
    }
}

/**
 * @brief 批量: 8-bit sRGB -> 线性 float(查找表, 逐位精确)
 */
inline void srgbBytesToLinearBatch(Color3D const* Source, LinearColor3D* Destination, size_t Count) noexcept
{
    for (size_t Index = 0; Index < Count; ++Index) {
        Destination[Index] = Source[Index].toLinear();
    }
}

// ---------- 类外定义 ----------
inline constexpr LinearColor3D::LinearColor3D(LinearColor4D const& Color) noexcept
    : Data {Color.r(), Color.g(), Color.b()}
{
}

inline constexpr LinearColor4D LinearColor3D::withAlpha(float Alpha) const noexcept
{
    return LinearColor4D {*this, Alpha};
}

inline SrgbColor3D LinearColor3D::toSrgb() const noexcept
{
    return SrgbColor3D(*this);
}

inline SrgbColor3D LinearColor3D::toSrgbFast() const noexcept
{
    return SrgbColor3D::fromLinearFast(*this);
}

inline SrgbColor4D LinearColor4D::toSrgb() const noexcept
{
    return SrgbColor4D(*this);
}

inline SrgbColor4D LinearColor4D::toSrgbFast() const noexcept
{
    return SrgbColor4D::fromLinearFast(*this);
}

inline LinearColor3D LinearColor3D::quantize() const
{
    SrgbColor3D const Srgb = toSrgb();
    auto toBytes = [](float Channel) {
        return static_cast<uint8_t>(std::clamp(std::round(Channel * 255.0f), 0.0f, 255.0f));
    };
    return fromByteSrgb(toBytes(Srgb.r()), toBytes(Srgb.g()), toBytes(Srgb.b()));
}

inline constexpr SrgbColor4D SrgbColor3D::withAlpha(float Alpha) const noexcept
{
    return SrgbColor4D(*this, Alpha);
}

} // namespace infra
