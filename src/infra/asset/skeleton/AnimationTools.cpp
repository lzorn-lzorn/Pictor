// ============================================================================
// AnimationTools.cpp — 重定向/根运动/量化/消减的实现
// ============================================================================
//
// 语义约定见 AnimationTools.hpp 头注释。实现要点:
//   * 全部为纯函数(输入只读, 返回新对象), 无静态可变状态;
//   * float16 换算手工实现(IEEE 754 half: 就近舍入/次正规数规范化),
//     不依赖硬件 F16C;
//   * 四元数量化: 丢弃模长最大分量, 存其余三分量(half) + 索引 + 符号;
//     反量化经 sqrt 重建后防御性归一化;
//   * RDP 用显式栈迭代(避免深递归), 每步取区间内最大垂直点距,
//     大于容差才保留分裂点 → 端点恒保留、结果确定。

#include <infra/asset/skeleton/AnimationTools.hpp>

#include <infra/asset/skeleton/SerdeHelpers.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

namespace infra::skeleton {

namespace {

inline constexpr uint32_t QuantizedClipSchemaVersion = 1;

// ========================= 量化: float16 换算 =========================

uint16_t floatToHalfImpl(float Value) noexcept
{
    uint32_t Bits = 0;
    std::memcpy(&Bits, &Value, sizeof(Bits));
    uint16_t const Sign = static_cast<uint16_t>((Bits >> 16) & 0x8000u);
    uint32_t const Exponent = (Bits >> 23) & 0xFFu;
    uint32_t const Mantissa = Bits & 0x7F'FFFFu;

    if (Exponent == 0xFFu) {                       // inf / nan
        if (Mantissa == 0) {
            return Sign | 0x7C00u;                 // ±inf
        }
        return static_cast<uint16_t>(Sign | 0x7E00u);   // nan(保留符号)
    }

    int32_t const Shifted = static_cast<int32_t>(Exponent) - 127 + 15;
    if (Shifted >= 0x1F) {
        return Sign | 0x7C00u;                     // 溢出 → ±inf
    }
    if (Shifted <= 0) {
        if (Shifted < -10) {
            return Sign;                           // 下溢 → ±0
        }
        uint32_t const M = Mantissa | 0x800000u;   // 补回隐式 1
        uint32_t const Shift = static_cast<uint32_t>(14 - Shifted);
        uint32_t const Rounded = M + (1u << (Shift - 1));   // 舍入半
        return static_cast<uint16_t>(Sign | (Rounded >> Shift));
    }
    uint32_t const Rounded = Mantissa + 0x1000u;   // 尾数 23 → 10 位就近舍入
    // 舍入可能进位: 尾数域溢出(0x400)必须计入指数, 直接 OR 会与
    // 已置位的指数位重叠而静默丢进位(如 0.499918 → 0.25 的缺陷)
    uint16_t const OutExp = static_cast<uint16_t>(Shifted)
                            + static_cast<uint16_t>(Rounded >> 23);
    uint16_t const OutMant = static_cast<uint16_t>(Rounded >> 13) & 0x3FFu;
    if (OutExp >= 0x1F) {
        return Sign | 0x7C00u;                     // 舍入溢出 → ±inf
    }
    return static_cast<uint16_t>(Sign | (static_cast<uint32_t>(OutExp) << 10) | OutMant);
}

float halfToFloatImpl(uint16_t Half) noexcept
{
    uint32_t const Sign = static_cast<uint32_t>(Half & 0x8000u) << 16;
    uint32_t const Exponent = (Half >> 10) & 0x1Fu;
    uint32_t const Mantissa = Half & 0x3FFu;
    uint32_t Bits = 0;
    if (Exponent == 0) {
        if (Mantissa == 0) {
            Bits = Sign;                           // ±0
        } else {
            uint32_t NormalExp = 127 - 15 + 1;     // 次正规数规范化起点
            uint32_t M = Mantissa;
            while ((M & 0x400u) == 0) {
                M <<= 1;
                --NormalExp;
            }
            M &= 0x3FFu;
            Bits = Sign | (NormalExp << 23) | (M << 13);
        }
    } else if (Exponent == 0x1Fu) {
        Bits = Sign | 0x7F80'0000u | (Mantissa << 13);   // inf / nan
    } else {
        Bits = Sign | ((Exponent - 15 + 127) << 23) | (Mantissa << 13);
    }
    float Out = 0.0f;
    std::memcpy(&Out, &Bits, sizeof(Out));
    return Out;
}

// ========================= 量化: 四元数最小三分量 =========================

[[nodiscard]] QuantizedKey4 quantizeQuat(Keyframe4 const& Key) noexcept
{
    float const Components[4] = {Key.X, Key.Y, Key.Z, Key.W};
    float Abs[4] = {std::fabs(Components[0]), std::fabs(Components[1]),
                    std::fabs(Components[2]), std::fabs(Components[3])};
    size_t Largest = 0;
    for (size_t Index = 1; Index < 4; ++Index) {
        if (Abs[Index] > Abs[Largest]) {
            Largest = Index;
        }
    }

    QuantizedKey4 Out{};
    Out.Time = Key.Time;
    Out.Dropped = static_cast<uint8_t>(Largest);
    Out.Sign = Components[Largest] < 0.0f ? 1 : 0;
    uint16_t* Stored[3] = {&Out.A, &Out.B, &Out.C};
    size_t Cursor = 0;
    for (size_t Index = 0; Index < 4; ++Index) {
        if (Index == Largest) {
            continue;
        }
        *Stored[Cursor++] = floatToHalfImpl(Components[Index]);
    }
    return Out;
}

[[nodiscard]] Keyframe4 dequantizeQuat(QuantizedKey4 const& Key) noexcept
{
    // 防御: 手工构造的非法 Dropped 钳制到合法范围(反序列化路径另行显式拒绝)
    size_t const DroppedIndex = std::min<size_t>(Key.Dropped, 3);
    uint16_t const Stored[3] = {Key.A, Key.B, Key.C};
    float Components[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    size_t Cursor = 0;
    float KnownSquaredSum = 0.0f;
    for (size_t Index = 0; Index < 4; ++Index) {
        if (Index == DroppedIndex) {
            continue;
        }
        float const Value = halfToFloatImpl(Stored[Cursor++]);
        Components[Index] = Value;
        KnownSquaredSum += Value * Value;
    }
    float Dropped = std::sqrt(std::max(0.0f, 1.0f - KnownSquaredSum));
    if (Key.Sign != 0) {
        Dropped = -Dropped;
    }
    Components[DroppedIndex] = Dropped;

    // 防御性归一化(半精度舍入可能使模长轻微偏离 1)
    float const Length = std::sqrt(Components[0] * Components[0]
                                   + Components[1] * Components[1]
                                   + Components[2] * Components[2]
                                   + Components[3] * Components[3]);
    if (Length > 1e-12f) {
        for (float& Component : Components) {
            Component /= Length;
        }
    }
    return Keyframe4{Key.Time, Components[0], Components[1], Components[2], Components[3]};
}

[[nodiscard]] QuantizedKey3 quantizeVec3(Keyframe3 const& Key) noexcept
{
    QuantizedKey3 Out{};   // 值初始化: 结构尾随填充字节确定(序列化字节稳定)
    Out.Time = Key.Time;
    Out.X = floatToHalfImpl(Key.X);
    Out.Y = floatToHalfImpl(Key.Y);
    Out.Z = floatToHalfImpl(Key.Z);
    return Out;
}

[[nodiscard]] Keyframe3 dequantizeVec3(QuantizedKey3 const& Key) noexcept
{
    return Keyframe3{Key.Time, halfToFloatImpl(Key.X), halfToFloatImpl(Key.Y),
                     halfToFloatImpl(Key.Z)};
}

// ========================= RDP 消减 =========================

struct Vec3D {
    float X{}, Y{}, Z{};
};

struct Vec4D {
    float X{}, Y{}, Z{}, W{};
};

[[nodiscard]] float clamp01(float Value) noexcept
{
    return Value < 0.0f ? 0.0f : (Value > 1.0f ? 1.0f : Value);
}

[[nodiscard]] float perpendicularDistance(Vec3D const& Point, Vec3D const& A,
                                          Vec3D const& B) noexcept
{
    float const ABX = B.X - A.X;
    float const ABY = B.Y - A.Y;
    float const ABZ = B.Z - A.Z;
    float const Length2 = ABX * ABX + ABY * ABY + ABZ * ABZ;
    float const APX = Point.X - A.X;
    float const APY = Point.Y - A.Y;
    float const APZ = Point.Z - A.Z;
    if (Length2 <= 1e-24f) {   // 退化线段: 退化为到端点距离
        return std::sqrt(APX * APX + APY * APY + APZ * APZ);
    }
    float const T = clamp01((APX * ABX + APY * ABY + APZ * ABZ) / Length2);
    float const DX = Point.X - (A.X + ABX * T);
    float const DY = Point.Y - (A.Y + ABY * T);
    float const DZ = Point.Z - (A.Z + ABZ * T);
    return std::sqrt(DX * DX + DY * DY + DZ * DZ);
}

[[nodiscard]] float perpendicularDistance(Vec4D const& Point, Vec4D const& A,
                                          Vec4D const& B) noexcept
{
    float const ABX = B.X - A.X;
    float const ABY = B.Y - A.Y;
    float const ABZ = B.Z - A.Z;
    float const ABW = B.W - A.W;
    float const Length2 = ABX * ABX + ABY * ABY + ABZ * ABZ + ABW * ABW;
    float const APX = Point.X - A.X;
    float const APY = Point.Y - A.Y;
    float const APZ = Point.Z - A.Z;
    float const APW = Point.W - A.W;
    if (Length2 <= 1e-24f) {   // 退化线段: 退化为到端点距离
        return std::sqrt(APX * APX + APY * APY + APZ * APZ + APW * APW);
    }
    float const T = clamp01((APX * ABX + APY * ABY + APZ * ABZ + APW * ABW) / Length2);
    float const DX = Point.X - (A.X + ABX * T);
    float const DY = Point.Y - (A.Y + ABY * T);
    float const DZ = Point.Z - (A.Z + ABZ * T);
    float const DW = Point.W - (A.W + ABW * T);
    return std::sqrt(DX * DX + DY * DY + DZ * DZ + DW * DW);
}

/** @brief 3D 点径上的 RDP(显式栈迭代; 保留端点, 分裂点需超容差)。 */
[[nodiscard]] std::vector<Keyframe3>
reducePath3(std::vector<Keyframe3> const& Keys, float Tolerance)
{
    if (Keys.size() <= 2) {
        return Keys;
    }
    std::vector<Vec3D> Points(Keys.size());
    for (size_t Index = 0; Index < Keys.size(); ++Index) {
        Points[Index] = Vec3D{Keys[Index].X, Keys[Index].Y, Keys[Index].Z};
    }
    std::vector<uint8_t> Keep(Keys.size(), 0);
    Keep.front() = 1;
    Keep.back() = 1;
    std::vector<std::pair<size_t, size_t>> Stack;
    Stack.emplace_back(0, Keys.size() - 1);
    while (!Stack.empty()) {
        auto const [Low, High] = Stack.back();
        Stack.pop_back();
        if (High - Low < 2) {
            continue;
        }
        float MaxDistance = 0.0f;
        size_t MaxIndex = Low + 1;
        for (size_t Index = Low + 1; Index < High; ++Index) {
            float const Distance =
                perpendicularDistance(Points[Index], Points[Low], Points[High]);
            if (Distance > MaxDistance) {
                MaxDistance = Distance;
                MaxIndex = Index;
            }
        }
        if (MaxDistance > Tolerance) {
            Keep[MaxIndex] = 1;
            Stack.emplace_back(MaxIndex, High);
            Stack.emplace_back(Low, MaxIndex);
        }
    }
    std::vector<Keyframe3> Out;
    Out.reserve(Keys.size());
    for (size_t Index = 0; Index < Keys.size(); ++Index) {
        if (Keep[Index] != 0) {
            Out.push_back(Keys[Index]);
        }
    }
    return Out;
}

/** @brief 4D 点径上的 RDP(旋转通道)。 */
[[nodiscard]] std::vector<Keyframe4>
reducePath4(std::vector<Keyframe4> const& Keys, float Tolerance)
{
    if (Keys.size() <= 2) {
        return Keys;
    }
    std::vector<Vec4D> Points(Keys.size());
    for (size_t Index = 0; Index < Keys.size(); ++Index) {
        Points[Index] =
            Vec4D{Keys[Index].X, Keys[Index].Y, Keys[Index].Z, Keys[Index].W};
    }
    std::vector<uint8_t> Keep(Keys.size(), 0);
    Keep.front() = 1;
    Keep.back() = 1;
    std::vector<std::pair<size_t, size_t>> Stack;
    Stack.emplace_back(0, Keys.size() - 1);
    while (!Stack.empty()) {
        auto const [Low, High] = Stack.back();
        Stack.pop_back();
        if (High - Low < 2) {
            continue;
        }
        float MaxDistance = 0.0f;
        size_t MaxIndex = Low + 1;
        for (size_t Index = Low + 1; Index < High; ++Index) {
            float const Distance =
                perpendicularDistance(Points[Index], Points[Low], Points[High]);
            if (Distance > MaxDistance) {
                MaxDistance = Distance;
                MaxIndex = Index;
            }
        }
        if (MaxDistance > Tolerance) {
            Keep[MaxIndex] = 1;
            Stack.emplace_back(MaxIndex, High);
            Stack.emplace_back(Low, MaxIndex);
        }
    }
    std::vector<Keyframe4> Out;
    Out.reserve(Keys.size());
    for (size_t Index = 0; Index < Keys.size(); ++Index) {
        if (Keep[Index] != 0) {
            Out.push_back(Keys[Index]);
        }
    }
    return Out;
}

// ========================= QuantizedClip ADT =========================

[[nodiscard]] SerdeADT quantizedChannelToAdt(QuantizedChannel const& Channel)
{
    SerdeObject Object;
    Object.emplace_back("boneIndex", SerdeADT{uint64_t{Channel.BoneIndex}});
    Object.emplace_back("positionKeys",
                        SerdeADT{impl::podArrayToBinary<QuantizedKey3>(Channel.PositionKeys)});
    Object.emplace_back("rotationKeys",
                        SerdeADT{impl::podArrayToBinary<QuantizedKey4>(Channel.RotationKeys)});
    Object.emplace_back("scaleKeys",
                        SerdeADT{impl::podArrayToBinary<QuantizedKey3>(Channel.ScaleKeys)});
    return SerdeADT{std::move(Object)};
}

[[nodiscard]] std::expected<QuantizedChannel, std::string>
quantizedChannelFromAdt(SerdeADT const& Node)
{
    std::expected<uint64_t, std::string> BoneIndex =
        impl::requireUintField(Node, "boneIndex");
    std::expected<SerdeBinary const*, std::string> PositionBlob =
        impl::requireBinaryField(Node, "positionKeys");
    std::expected<SerdeBinary const*, std::string> RotationBlob =
        impl::requireBinaryField(Node, "rotationKeys");
    std::expected<SerdeBinary const*, std::string> ScaleBlob =
        impl::requireBinaryField(Node, "scaleKeys");
    if (!BoneIndex || !PositionBlob || !RotationBlob || !ScaleBlob) {
        std::string Error = "quantized clip deserialize: channel: ";
        if (!BoneIndex) {
            Error += BoneIndex.error();
        } else if (!PositionBlob) {
            Error += PositionBlob.error();
        } else if (!RotationBlob) {
            Error += RotationBlob.error();
        } else {
            Error += ScaleBlob.error();
        }
        return std::unexpected(std::move(Error));
    }
    if (*BoneIndex > 0xFFFF'FFFFull) {
        return std::unexpected("quantized clip deserialize: boneIndex out of range");
    }

    QuantizedChannel Out;
    Out.BoneIndex = static_cast<uint32_t>(*BoneIndex);
    std::expected<std::vector<QuantizedKey3>, std::string> Positions =
        impl::podArrayFromBinary<QuantizedKey3>(**PositionBlob, "quantized positionKeys");
    std::expected<std::vector<QuantizedKey4>, std::string> Rotations =
        impl::podArrayFromBinary<QuantizedKey4>(**RotationBlob, "quantized rotationKeys");
    std::expected<std::vector<QuantizedKey3>, std::string> Scales =
        impl::podArrayFromBinary<QuantizedKey3>(**ScaleBlob, "quantized scaleKeys");
    if (!Positions || !Rotations || !Scales) {
        std::string Error = "quantized clip deserialize: channel: ";
        if (!Positions) {
            Error += Positions.error();
        } else if (!Rotations) {
            Error += Rotations.error();
        } else {
            Error += Scales.error();
        }
        return std::unexpected(std::move(Error));
    }
    Out.PositionKeys = std::move(*Positions);
    Out.RotationKeys = std::move(*Rotations);
    Out.ScaleKeys = std::move(*Scales);

    for (QuantizedKey4 const& Key : Out.RotationKeys) {
        if (Key.Dropped >= 4 || Key.Sign > 1) {
            return std::unexpected(
                "quantized clip deserialize: invalid quaternion drop/sign encoding");
        }
    }
    return Out;
}

} // namespace

// ========================= 公共 API =========================

uint16_t floatToHalf(float Value) noexcept
{
    return floatToHalfImpl(Value);
}

float halfToFloat(uint16_t Half) noexcept
{
    return halfToFloatImpl(Half);
}

AnimationClipData doRetarget(AnimationClipData const& Clip, RetargetProfile const& Profile)
{
    AnimationClipData Out;
    Out.Name = Clip.Name;
    Out.Duration = Clip.Duration;
    Out.Events = Clip.Events;
    Out.Channels.reserve(Clip.Channels.size());
    for (BoneChannel const& Channel : Clip.Channels) {
        for (auto const& [Source, Target] : Profile.BoneMap) {
            if (Source == Channel.BoneIndex) {
                BoneChannel Remapped = Channel;
                Remapped.BoneIndex = Target;
                Out.Channels.push_back(std::move(Remapped));
                break;
            }
        }
    }
    return Out;
}

std::expected<std::pair<AnimationClipData, MotionTrack>, std::string>
extractRootMotion(AnimationClipData const& Clip, uint32_t RootBoneIndex)
{
    AnimationClipData Result = Clip;
    MotionTrack Track;
    bool Found = false;
    for (BoneChannel& Channel : Result.Channels) {
        if (Channel.BoneIndex == RootBoneIndex) {
            Found = true;
            Track.PositionKeys = std::move(Channel.PositionKeys);
            Channel.PositionKeys.clear();
            break;
        }
    }
    if (!Found) {
        return std::unexpected("extractRootMotion: clip '" + Clip.Name
                               + "' has no channel for bone "
                               + std::to_string(RootBoneIndex));
    }
    return std::pair<AnimationClipData, MotionTrack>{std::move(Result), std::move(Track)};
}

QuantizedClip quantizeClip(AnimationClipData const& Clip)
{
    QuantizedClip Out;
    Out.Name = Clip.Name;
    Out.Duration = Clip.Duration;
    Out.Events = Clip.Events;
    Out.Channels.reserve(Clip.Channels.size());
    for (BoneChannel const& Channel : Clip.Channels) {
        QuantizedChannel Quantized;
        Quantized.BoneIndex = Channel.BoneIndex;
        Quantized.PositionKeys.reserve(Channel.PositionKeys.size());
        for (Keyframe3 const& Key : Channel.PositionKeys) {
            Quantized.PositionKeys.push_back(quantizeVec3(Key));
        }
        Quantized.RotationKeys.reserve(Channel.RotationKeys.size());
        for (Keyframe4 const& Key : Channel.RotationKeys) {
            Quantized.RotationKeys.push_back(quantizeQuat(Key));
        }
        Quantized.ScaleKeys.reserve(Channel.ScaleKeys.size());
        for (Keyframe3 const& Key : Channel.ScaleKeys) {
            Quantized.ScaleKeys.push_back(quantizeVec3(Key));
        }
        Out.Channels.push_back(std::move(Quantized));
    }
    return Out;
}

AnimationClipData dequantizeClip(QuantizedClip const& Clip)
{
    AnimationClipData Out;
    Out.Name = Clip.Name;
    Out.Duration = Clip.Duration;
    Out.Events = Clip.Events;
    Out.Channels.reserve(Clip.Channels.size());
    for (QuantizedChannel const& Channel : Clip.Channels) {
        BoneChannel Dequantized;
        Dequantized.BoneIndex = Channel.BoneIndex;
        Dequantized.PositionKeys.reserve(Channel.PositionKeys.size());
        for (QuantizedKey3 const& Key : Channel.PositionKeys) {
            Dequantized.PositionKeys.push_back(dequantizeVec3(Key));
        }
        Dequantized.RotationKeys.reserve(Channel.RotationKeys.size());
        for (QuantizedKey4 const& Key : Channel.RotationKeys) {
            Dequantized.RotationKeys.push_back(dequantizeQuat(Key));
        }
        Dequantized.ScaleKeys.reserve(Channel.ScaleKeys.size());
        for (QuantizedKey3 const& Key : Channel.ScaleKeys) {
            Dequantized.ScaleKeys.push_back(dequantizeVec3(Key));
        }
        Out.Channels.push_back(std::move(Dequantized));
    }
    return Out;
}

AnimationClipData reduceKeys(AnimationClipData const& Clip, float PositionTolerance,
                             float RotationTolerance)
{
    AnimationClipData Out;
    Out.Name = Clip.Name;
    Out.Duration = Clip.Duration;
    Out.Events = Clip.Events;
    Out.Channels.reserve(Clip.Channels.size());
    for (BoneChannel const& Channel : Clip.Channels) {
        BoneChannel Reduced;
        Reduced.BoneIndex = Channel.BoneIndex;
        if (PositionTolerance >= 0.0f) {
            Reduced.PositionKeys = reducePath3(Channel.PositionKeys, PositionTolerance);
            Reduced.ScaleKeys = reducePath3(Channel.ScaleKeys, PositionTolerance);
        } else {
            Reduced.PositionKeys = Channel.PositionKeys;
            Reduced.ScaleKeys = Channel.ScaleKeys;
        }
        if (RotationTolerance >= 0.0f) {
            Reduced.RotationKeys = reducePath4(Channel.RotationKeys, RotationTolerance);
        } else {
            Reduced.RotationKeys = Channel.RotationKeys;
        }
        Out.Channels.push_back(std::move(Reduced));
    }
    return Out;
}

std::expected<std::vector<std::byte>, std::string> QuantizedClip::serialize() const
{
    if (!std::isfinite(Duration) || Duration < 0.0f) {
        return std::unexpected("quantized clip serialize: duration must be finite");
    }

    SerdeArray ChannelArray;
    ChannelArray.reserve(Channels.size());
    for (QuantizedChannel const& Channel : Channels) {
        ChannelArray.push_back(quantizedChannelToAdt(Channel));
    }

    SerdeArray EventArray;
    EventArray.reserve(Events.size());
    for (EventKey const& Event : Events) {
        SerdeObject Object;
        Object.emplace_back("time", SerdeADT{static_cast<double>(Event.Time)});
        Object.emplace_back("name", SerdeADT{Event.Name});
        EventArray.push_back(SerdeADT{std::move(Object)});
    }

    SerdeObject Object;
    Object.emplace_back("version", SerdeADT{uint64_t{QuantizedClipSchemaVersion}});
    Object.emplace_back("name", SerdeADT{Name});
    Object.emplace_back("duration", SerdeADT{static_cast<double>(Duration)});
    Object.emplace_back("channels", SerdeADT{std::move(ChannelArray)});
    Object.emplace_back("events", SerdeADT{std::move(EventArray)});

    return impl::serializeAdt(SerdeADT{std::move(Object)});
}

std::expected<QuantizedClip, std::string>
QuantizedClip::deserialize(std::span<std::byte const> Bytes)
{
    std::expected<SerdeADT, std::string> Root = impl::parseAdt(Bytes);
    if (!Root) {
        return std::unexpected("quantized clip deserialize: " + Root.error());
    }

    std::expected<uint64_t, std::string> Version = impl::requireUintField(*Root, "version");
    if (!Version) {
        return std::unexpected(std::move(Version.error()));
    }
    if (*Version != QuantizedClipSchemaVersion) {
        return std::unexpected("quantized clip deserialize: unsupported schema version "
                               + std::to_string(*Version));
    }

    std::expected<std::string, std::string> Name = impl::requireStringField(*Root, "name");
    std::expected<double, std::string> Duration =
        impl::requireDoubleField(*Root, "duration");
    std::expected<SerdeArray const*, std::string> Channels =
        impl::requireArrayField(*Root, "channels");
    std::expected<SerdeArray const*, std::string> Events =
        impl::requireArrayField(*Root, "events");
    if (!Name || !Duration || !Channels || !Events) {
        std::string Error = "quantized clip deserialize: ";
        if (!Name) {
            Error += Name.error();
        } else if (!Duration) {
            Error += Duration.error();
        } else if (!Channels) {
            Error += Channels.error();
        } else {
            Error += Events.error();
        }
        return std::unexpected(std::move(Error));
    }
    if (!std::isfinite(*Duration) || *Duration < 0.0) {
        return std::unexpected("quantized clip deserialize: duration must be finite");
    }

    QuantizedClip Out;
    Out.Name = std::move(*Name);
    Out.Duration = static_cast<float>(*Duration);

    Out.Channels.reserve((*Channels)->size());
    for (SerdeADT const& ChannelNode : **Channels) {
        std::expected<QuantizedChannel, std::string> Channel =
            quantizedChannelFromAdt(ChannelNode);
        if (!Channel) {
            return std::unexpected(std::move(Channel.error()));
        }
        Out.Channels.push_back(std::move(*Channel));
    }

    Out.Events.reserve((*Events)->size());
    for (SerdeADT const& EventNode : **Events) {
        std::expected<double, std::string> Time = impl::requireDoubleField(EventNode, "time");
        std::expected<std::string, std::string> EventName =
            impl::requireStringField(EventNode, "name");
        if (!Time || !EventName) {
            return std::unexpected("quantized clip deserialize: event: "
                                   + (Time ? EventName.error() : Time.error()));
        }
        Out.Events.push_back(EventKey{static_cast<float>(*Time), std::move(*EventName)});
    }
    return Out;
}

} // namespace infra::skeleton
