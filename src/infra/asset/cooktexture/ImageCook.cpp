// ============================================================================
// ImageCook.cpp — RGBA8 图像处理实现(纯确定性, 无静态可变状态)
// ============================================================================
//
// 实现要点:
//   * 双线性缩放: 像素中心对齐 + 边缘钳制, 浮点累加后四舍五入;
//   * mip 盒式平均: uint32 域内求和 (+2)/4 四舍五入, 奇数边钳制采样;
//   * sRGB 转换: srgb→linear 用静态 256 项 LUT(magic static 线程安全);
//     linear→srgb 逐像素公式计算, 输入/输出均钳制;
//   * 序列化经 infra::getEngineFor(ESerdeBackend::Binary), 字段序固定。

#include <infra/asset/cooktexture/ImageCook.hpp>

#include <infra/serde/SerdeEngineFactory.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>
#include <utility>

namespace infra::cooktexture {

namespace {

/** @brief 像素数是否与尺寸一致。 */
[[nodiscard]] bool isImageValid(ImageBuffer const& Image) noexcept
{
    return Image.Width != 0 && Image.Height != 0
        && Image.Pixels.size() == static_cast<uint64_t>(Image.Width) * Image.Height * 4;
}

/** @brief 钳制采样坐标到 [0, 尺寸-1](要求尺寸 >= 1)。 */
[[nodiscard]] uint32_t clampCoord(float Value, uint32_t MaxExclusive) noexcept
{
    return static_cast<uint32_t>(
        std::clamp(Value, 0.0f, static_cast<float>(MaxExclusive - 1)));
}

/** @brief float 像素值四舍五入到 uint8(值已在 [0, 255] 域)。 */
[[nodiscard]] uint8_t roundToByte(float Value) noexcept
{
    return static_cast<uint8_t>(std::clamp(Value, 0.0f, 255.0f) + 0.5f);
}

/** @brief sRGB→线性 256 项查找表(一次性静态初始化)。 */
[[nodiscard]] std::array<float, 256> const& getSrgbToLinearLut() noexcept
{
    static std::array<float, 256> const Lut = [] {
        std::array<float, 256> Table{};
        for (uint32_t Index = 0; Index < 256; ++Index) {
            float const C = static_cast<float>(Index) / 255.0f;
            Table[Index] = C <= 0.04045f ? C / 12.92f
                                         : std::pow((C + 0.055f) / 1.055f, 2.4f);
        }
        return Table;
    }();
    return Lut;
}

/** @brief 线性 → sRGB 单字节(输入钳制到 [0,1], 输出四舍五入)。 */
[[nodiscard]] uint8_t linearToSrgbByte(float Linear) noexcept
{
    float const Clamped = std::clamp(Linear, 0.0f, 1.0f);
    float Srgb = Clamped <= 0.0031308f
                     ? 12.92f * Clamped
                     : 1.055f * std::pow(Clamped, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::clamp(Srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
}

/** @brief 上一层 → 下一层: 2x2 盒式平均(sRGB 域, uint 四舍五入)。 */
[[nodiscard]] ImageBuffer doHalfBoxAverage(ImageBuffer const& Source)
{
    uint32_t const DstW = (std::max)(Source.Width / 2, 1u);
    uint32_t const DstH = (std::max)(Source.Height / 2, 1u);
    ImageBuffer Out{DstW, DstH, std::vector<uint8_t>(static_cast<size_t>(DstW) * DstH * 4)};
    for (uint32_t Y = 0; Y < DstH; ++Y) {
        uint32_t const Sy0 = 2 * Y;
        uint32_t const Sy1 = (std::min)(Sy0 + 1, Source.Height - 1);
        for (uint32_t X = 0; X < DstW; ++X) {
            uint32_t const Sx0 = 2 * X;
            uint32_t const Sx1 = (std::min)(Sx0 + 1, Source.Width - 1);
            size_t const DstBase = (static_cast<size_t>(Y) * DstW + X) * 4;
            for (uint32_t Channel = 0; Channel < 4; ++Channel) {
                uint32_t const Sum = Source.Pixels[(static_cast<size_t>(Sy0) * Source.Width + Sx0) * 4 + Channel]
                                   + Source.Pixels[(static_cast<size_t>(Sy0) * Source.Width + Sx1) * 4 + Channel]
                                   + Source.Pixels[(static_cast<size_t>(Sy1) * Source.Width + Sx0) * 4 + Channel]
                                   + Source.Pixels[(static_cast<size_t>(Sy1) * Source.Width + Sx1) * 4 + Channel];
                Out.Pixels[DstBase + Channel] = static_cast<uint8_t>((Sum + 2u) / 4u);
            }
        }
    }
    return Out;
}

/** @brief 上一层(sRGB)→ 下一层: RGB 经线性空间 2x2 盒式平均, alpha 直接平均。 */
[[nodiscard]] ImageBuffer doHalfBoxAverageLinear(ImageBuffer const& Source)
{
    uint32_t const DstW = (std::max)(Source.Width / 2, 1u);
    uint32_t const DstH = (std::max)(Source.Height / 2, 1u);
    ImageBuffer Out{DstW, DstH, std::vector<uint8_t>(static_cast<size_t>(DstW) * DstH * 4)};
    std::array<float, 256> const& Lut = getSrgbToLinearLut();
    for (uint32_t Y = 0; Y < DstH; ++Y) {
        uint32_t const Sy0 = 2 * Y;
        uint32_t const Sy1 = (std::min)(Sy0 + 1, Source.Height - 1);
        for (uint32_t X = 0; X < DstW; ++X) {
            uint32_t const Sx0 = 2 * X;
            uint32_t const Sx1 = (std::min)(Sx0 + 1, Source.Width - 1);
            size_t const DstBase = (static_cast<size_t>(Y) * DstW + X) * 4;
            for (uint32_t Channel = 0; Channel < 3; ++Channel) {
                float const Sum = Lut[Source.Pixels[(static_cast<size_t>(Sy0) * Source.Width + Sx0) * 4 + Channel]]
                                + Lut[Source.Pixels[(static_cast<size_t>(Sy0) * Source.Width + Sx1) * 4 + Channel]]
                                + Lut[Source.Pixels[(static_cast<size_t>(Sy1) * Source.Width + Sx0) * 4 + Channel]]
                                + Lut[Source.Pixels[(static_cast<size_t>(Sy1) * Source.Width + Sx1) * 4 + Channel]];
                Out.Pixels[DstBase + Channel] = linearToSrgbByte(Sum * 0.25f);
            }
            uint32_t const AlphaSum =
                  Source.Pixels[(static_cast<size_t>(Sy0) * Source.Width + Sx0) * 4 + 3]
                + Source.Pixels[(static_cast<size_t>(Sy0) * Source.Width + Sx1) * 4 + 3]
                + Source.Pixels[(static_cast<size_t>(Sy1) * Source.Width + Sx0) * 4 + 3]
                + Source.Pixels[(static_cast<size_t>(Sy1) * Source.Width + Sx1) * 4 + 3];
            Out.Pixels[DstBase + 3] = static_cast<uint8_t>((AlphaSum + 2u) / 4u);
        }
    }
    return Out;
}

/** @brief 不超过 Value 的最大 2 的幂(0 → 0, 1 → 1)。 */
[[nodiscard]] uint32_t getFloorPow2(uint32_t Value) noexcept
{
    if (Value <= 1) {
        return Value;
    }
    uint32_t Result = 1;
    while (Result <= Value / 2) {
        Result *= 2;
    }
    return Result;
}

/** @brief 最接近 Value 的 2 的幂(距离相等取上界; 上界溢出 uint32 时取下界)。 */
[[nodiscard]] uint32_t getNearestPow2(uint32_t Value) noexcept
{
    uint32_t const Lower = getFloorPow2(Value);
    if (Lower >= 0x80000000u) {
        return Lower; // 上界 2^32 溢出, 只能取 2^31
    }
    uint64_t const Upper = static_cast<uint64_t>(Lower) * 2;
    return static_cast<uint64_t>(Value) - Lower < Upper - Value ? Lower
                                                                 : static_cast<uint32_t>(Upper);
}

/** @brief 从对象 ADT 读非负整数字段(int/uint 均接受)。 */
[[nodiscard]] std::expected<uint64_t, std::string>
readAdtUint(SerdeADT const& Value, std::string_view FieldName)
{
    if (Value.isUint()) {
        return Value.asUint();
    }
    if (Value.isInt()) {
        int64_t const Signed = Value.asInt();
        if (Signed < 0) {
            return std::unexpected("cooktexture: field '" + std::string(FieldName)
                                   + "' must be non-negative");
        }
        return static_cast<uint64_t>(Signed);
    }
    return std::unexpected("cooktexture: field '" + std::string(FieldName)
                           + "' must be an integer");
}

} // namespace

// ========================= 双线性缩放 =========================

ImageBuffer resizeBilinear(ImageBuffer const& Image, uint32_t NewW, uint32_t NewH)
{
    if (!isImageValid(Image) || NewW == 0 || NewH == 0) {
        return ImageBuffer{};
    }
    ImageBuffer Out{NewW, NewH, std::vector<uint8_t>(static_cast<size_t>(NewW) * NewH * 4)};
    float const ScaleX = static_cast<float>(Image.Width) / static_cast<float>(NewW);
    float const ScaleY = static_cast<float>(Image.Height) / static_cast<float>(NewH);
    for (uint32_t Y = 0; Y < NewH; ++Y) {
        float const SrcY = std::clamp((static_cast<float>(Y) + 0.5f) * ScaleY - 0.5f,
                                      0.0f, static_cast<float>(Image.Height - 1));
        uint32_t const Y0 = clampCoord(SrcY, Image.Height);
        uint32_t const Y1 = (std::min)(Y0 + 1, Image.Height - 1);
        float const Fy = SrcY - static_cast<float>(Y0);
        for (uint32_t X = 0; X < NewW; ++X) {
            float const SrcX = std::clamp((static_cast<float>(X) + 0.5f) * ScaleX - 0.5f,
                                          0.0f, static_cast<float>(Image.Width - 1));
            uint32_t const X0 = clampCoord(SrcX, Image.Width);
            uint32_t const X1 = (std::min)(X0 + 1, Image.Width - 1);
            float const Fx = SrcX - static_cast<float>(X0);
            size_t const DstBase = (static_cast<size_t>(Y) * NewW + X) * 4;
            for (uint32_t Channel = 0; Channel < 4; ++Channel) {
                float const S00 = static_cast<float>(
                    Image.Pixels[(static_cast<size_t>(Y0) * Image.Width + X0) * 4 + Channel]);
                float const S01 = static_cast<float>(
                    Image.Pixels[(static_cast<size_t>(Y0) * Image.Width + X1) * 4 + Channel]);
                float const S10 = static_cast<float>(
                    Image.Pixels[(static_cast<size_t>(Y1) * Image.Width + X0) * 4 + Channel]);
                float const S11 = static_cast<float>(
                    Image.Pixels[(static_cast<size_t>(Y1) * Image.Width + X1) * 4 + Channel]);
                float const Top = S00 * (1.0f - Fx) + S01 * Fx;
                float const Bottom = S10 * (1.0f - Fx) + S11 * Fx;
                Out.Pixels[DstBase + Channel] = roundToByte(Top * (1.0f - Fy) + Bottom * Fy);
            }
        }
    }
    return Out;
}

// ========================= mip 链 =========================

std::vector<ImageBuffer> computeMipChain(ImageBuffer const& Image, uint32_t LevelCount)
{
    if (!isImageValid(Image)) {
        return {};
    }
    std::vector<ImageBuffer> Chain;
    Chain.push_back(Image);
    if (LevelCount == 0) {
        while (Chain.back().Width > 1 || Chain.back().Height > 1) {
            Chain.push_back(doHalfBoxAverage(Chain.back()));
        }
    }
    else {
        Chain.reserve(LevelCount);
        while (Chain.size() < LevelCount) {
            Chain.push_back(doHalfBoxAverage(Chain.back()));
        }
    }
    return Chain;
}

// ========================= 颜色空间 =========================

ImageBuffer doConvertSrgbToLinear(ImageBuffer const& Image)
{
    if (!isImageValid(Image)) {
        return ImageBuffer{};
    }
    ImageBuffer Out = Image;
    std::array<float, 256> const& Lut = getSrgbToLinearLut();
    for (size_t Index = 0; Index < Out.Pixels.size(); Index += 4) {
        Out.Pixels[Index + 0] = static_cast<uint8_t>(std::clamp(
            Lut[Out.Pixels[Index + 0]] * 255.0f, 0.0f, 255.0f) + 0.5f);
        Out.Pixels[Index + 1] = static_cast<uint8_t>(std::clamp(
            Lut[Out.Pixels[Index + 1]] * 255.0f, 0.0f, 255.0f) + 0.5f);
        Out.Pixels[Index + 2] = static_cast<uint8_t>(std::clamp(
            Lut[Out.Pixels[Index + 2]] * 255.0f, 0.0f, 255.0f) + 0.5f);
        // alpha 原样保留
    }
    return Out;
}

ImageBuffer doConvertLinearToSrgb(ImageBuffer const& Image)
{
    if (!isImageValid(Image)) {
        return ImageBuffer{};
    }
    ImageBuffer Out = Image;
    for (size_t Index = 0; Index < Out.Pixels.size(); Index += 4) {
        Out.Pixels[Index + 0] = linearToSrgbByte(
            static_cast<float>(Out.Pixels[Index + 0]) / 255.0f);
        Out.Pixels[Index + 1] = linearToSrgbByte(
            static_cast<float>(Out.Pixels[Index + 1]) / 255.0f);
        Out.Pixels[Index + 2] = linearToSrgbByte(
            static_cast<float>(Out.Pixels[Index + 2]) / 255.0f);
        // alpha 原样保留
    }
    return Out;
}

std::vector<ImageBuffer> computeMipChainSrgb(ImageBuffer const& Image, uint32_t LevelCount)
{
    if (!isImageValid(Image)) {
        return {};
    }
    std::vector<ImageBuffer> Chain;
    Chain.push_back(Image);
    if (LevelCount == 0) {
        while (Chain.back().Width > 1 || Chain.back().Height > 1) {
            Chain.push_back(doHalfBoxAverageLinear(Chain.back()));
        }
    }
    else {
        Chain.reserve(LevelCount);
        while (Chain.size() < LevelCount) {
            Chain.push_back(doHalfBoxAverageLinear(Chain.back()));
        }
    }
    return Chain;
}

// ========================= 尺寸规范化 =========================

ImageBuffer normalizeSize(ImageBuffer const& Image, ESizePolicy Policy)
{
    if (!isImageValid(Image)) {
        return ImageBuffer{};
    }
    uint32_t TargetW = Image.Width;
    uint32_t TargetH = Image.Height;
    switch (Policy) {
    case ESizePolicy::Keep:
        return Image;
    case ESizePolicy::FloorPow2:
        TargetW = getFloorPow2(Image.Width);
        TargetH = getFloorPow2(Image.Height);
        break;
    case ESizePolicy::NearestPow2:
        TargetW = getNearestPow2(Image.Width);
        TargetH = getNearestPow2(Image.Height);
        break;
    }
    return resizeBilinear(Image, TargetW, TargetH);
}

// ========================= 序列化 =========================

std::expected<std::vector<std::byte>, std::string> serializeImage(ImageBuffer const& Image)
{
    if (!isImageValid(Image)) {
        return std::unexpected("cooktexture: serializeImage: image size/pixel mismatch");
    }
    SerdeObject Object;
    Object.emplace_back("w", SerdeADT{static_cast<uint64_t>(Image.Width)});
    Object.emplace_back("h", SerdeADT{static_cast<uint64_t>(Image.Height)});
    SerdeBinary PixelsBytes(Image.Pixels.size());
    std::memcpy(PixelsBytes.data(), Image.Pixels.data(), Image.Pixels.size());
    Object.emplace_back("pixels", SerdeADT{std::move(PixelsBytes)});
    SerdeADT Adt{std::move(Object)};
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("cooktexture: binary serde backend unavailable");
    }
    return Engine->serializeBytes(Adt);
}

std::expected<ImageBuffer, std::string> deserializeImage(std::span<std::byte const> Bytes)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("cooktexture: binary serde backend unavailable");
    }
    std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected(std::move(Parsed.error()));
    }
    auto const* ObjectPtr = Parsed->tryAs<std::unique_ptr<SerdeObject>>();
    if (ObjectPtr == nullptr || *ObjectPtr == nullptr) {
        return std::unexpected("cooktexture: deserializeImage: expected object");
    }
    SerdeObject const& Object = **ObjectPtr;
    uint64_t Width = 0;
    uint64_t Height = 0;
    SerdeBinary const* Pixels = nullptr;
    for (auto const& [Key, Value] : Object) {
        if (Key == "w") {
            std::expected<uint64_t, std::string> Read = readAdtUint(Value, "w");
            if (!Read) {
                return std::unexpected(std::move(Read.error()));
            }
            Width = *Read;
        }
        else if (Key == "h") {
            std::expected<uint64_t, std::string> Read = readAdtUint(Value, "h");
            if (!Read) {
                return std::unexpected(std::move(Read.error()));
            }
            Height = *Read;
        }
        else if (Key == "pixels") {
            Pixels = Value.tryAs<SerdeBinary>();
            if (Pixels == nullptr) {
                return std::unexpected("cooktexture: deserializeImage: field 'pixels' must be binary");
            }
        }
    }
    if (Pixels == nullptr) {
        return std::unexpected("cooktexture: deserializeImage: missing field 'pixels'");
    }
    constexpr uint64_t MaxDimension = 1u << 15;
    if (Width == 0 || Height == 0 || Width > MaxDimension || Height > MaxDimension) {
        return std::unexpected("cooktexture: deserializeImage: dimensions out of range");
    }
    if (Pixels->size() != Width * Height * 4) {
        return std::unexpected("cooktexture: deserializeImage: pixel data size mismatch");
    }
    ImageBuffer Out;
    Out.Width = static_cast<uint32_t>(Width);
    Out.Height = static_cast<uint32_t>(Height);
    Out.Pixels.resize(Pixels->size());
    std::memcpy(Out.Pixels.data(), Pixels->data(), Pixels->size());
    return Out;
}

} // namespace infra::cooktexture
