// ============================================================================
// AnimationClipData.cpp — 动画剪辑中间表示的序列化与采样
// ============================================================================
//
// 格式见 AnimationClipData.hpp 头注释。实现要点:
//   * 关键帧 POD 数组按整块 SerdeBinary 进出;
//   * 采样按"有序 + 钳制端点 + 区间插值"契约, 时间轴异常(非有限)时
//     安全回退端点/零值, 不产生 NaN 传播;
//   * 旋转采样使用 nlerp(线性混合后归一化; 反向点积取最短弧), 退化
//     (两四元数相同)时回退首端。

#include <infra/asset/skeleton/AnimationClipData.hpp>

#include <infra/asset/skeleton/SerdeHelpers.hpp>

#include <cmath>
#include <string>
#include <utility>

namespace infra::skeleton {

namespace {

inline constexpr uint32_t ClipSchemaVersion = 1;
inline constexpr float DefaultQuatW = 1.0f;

[[nodiscard]] bool finiteTimes(std::vector<Keyframe3> const& Keys) noexcept
{
    for (Keyframe3 const& Key : Keys) {
        if (!std::isfinite(Key.Time)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool finiteTimes(std::vector<Keyframe4> const& Keys) noexcept
{
    for (Keyframe4 const& Key : Keys) {
        if (!std::isfinite(Key.Time)) {
            return false;
        }
    }
    return true;
}

/** @brief 区间定位(有序序列; 假定 Time 严格位于 (首, 尾) 内)。 */
[[nodiscard]] size_t locateSegmentInterior(std::span<Keyframe3 const> Keys,
                                           float Time) noexcept
{
    size_t Low = 0;
    size_t High = Keys.size() - 1;
    while (High - Low > 1) {
        size_t const Mid = Low + (High - Low) / 2;
        if (Keys[Mid].Time <= Time) {
            Low = Mid;
        } else {
            High = Mid;
        }
    }
    return Low;
}

[[nodiscard]] size_t locateSegmentInterior(std::span<Keyframe4 const> Keys,
                                           float Time) noexcept
{
    size_t Low = 0;
    size_t High = Keys.size() - 1;
    while (High - Low > 1) {
        size_t const Mid = Low + (High - Low) / 2;
        if (Keys[Mid].Time <= Time) {
            Low = Mid;
        } else {
            High = Mid;
        }
    }
    return Low;
}

[[nodiscard]] BoneChannel const* findChannel(AnimationClipData const& Clip,
                                             uint32_t BoneIndex) noexcept
{
    for (BoneChannel const& Channel : Clip.Channels) {
        if (Channel.BoneIndex == BoneIndex) {
            return &Channel;
        }
    }
    return nullptr;
}

/** @brief 序列化/反序列化单个通道(ADT 构造与解析; 返回诊断)。 */
[[nodiscard]] SerdeADT channelToAdt(BoneChannel const& Channel)
{
    SerdeObject Object;
    Object.emplace_back("boneIndex", SerdeADT{uint64_t{Channel.BoneIndex}});
    Object.emplace_back("positionKeys",
                        SerdeADT{impl::podArrayToBinary<Keyframe3>(Channel.PositionKeys)});
    Object.emplace_back("rotationKeys",
                        SerdeADT{impl::podArrayToBinary<Keyframe4>(Channel.RotationKeys)});
    Object.emplace_back("scaleKeys",
                        SerdeADT{impl::podArrayToBinary<Keyframe3>(Channel.ScaleKeys)});
    return SerdeADT{std::move(Object)};
}

[[nodiscard]] std::expected<BoneChannel, std::string> channelFromAdt(SerdeADT const& Node)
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
        std::string Error = "clip deserialize: channel: ";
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
        return std::unexpected("clip deserialize: channel boneIndex out of range");
    }

    BoneChannel Out;
    Out.BoneIndex = static_cast<uint32_t>(*BoneIndex);
    std::expected<std::vector<Keyframe3>, std::string> Positions =
        impl::podArrayFromBinary<Keyframe3>(**PositionBlob, "clip positionKeys");
    std::expected<std::vector<Keyframe4>, std::string> Rotations =
        impl::podArrayFromBinary<Keyframe4>(**RotationBlob, "clip rotationKeys");
    std::expected<std::vector<Keyframe3>, std::string> Scales =
        impl::podArrayFromBinary<Keyframe3>(**ScaleBlob, "clip scaleKeys");
    if (!Positions || !Rotations || !Scales) {
        std::string Error = "clip deserialize: channel: ";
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

    if (!finiteTimes(Out.PositionKeys) || !finiteTimes(Out.RotationKeys)
        || !finiteTimes(Out.ScaleKeys)) {
        return std::unexpected("clip deserialize: channel contains non-finite key time");
    }
    return Out;
}

[[nodiscard]] std::expected<EventKey, std::string> eventFromAdt(SerdeADT const& Node)
{
    std::expected<double, std::string> Time = impl::requireDoubleField(Node, "time");
    std::expected<std::string, std::string> Name = impl::requireStringField(Node, "name");
    if (!Time || !Name) {
        return std::unexpected("clip deserialize: event: "
                               + (Time ? Name.error() : Time.error()));
    }
    if (!std::isfinite(*Time)) {
        return std::unexpected("clip deserialize: event time is not finite");
    }
    return EventKey{static_cast<float>(*Time), std::move(*Name)};
}

} // namespace

std::expected<std::vector<std::byte>, std::string> AnimationClipData::serialize() const
{
    if (!std::isfinite(Duration) || Duration < 0.0f) {
        return std::unexpected("clip serialize: duration must be finite and non-negative");
    }

    SerdeArray ChannelArray;
    ChannelArray.reserve(Channels.size());
    for (BoneChannel const& Channel : Channels) {
        ChannelArray.push_back(channelToAdt(Channel));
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
    Object.emplace_back("version", SerdeADT{uint64_t{ClipSchemaVersion}});
    Object.emplace_back("name", SerdeADT{Name});
    Object.emplace_back("duration", SerdeADT{static_cast<double>(Duration)});
    Object.emplace_back("channels", SerdeADT{std::move(ChannelArray)});
    Object.emplace_back("events", SerdeADT{std::move(EventArray)});

    return impl::serializeAdt(SerdeADT{std::move(Object)});
}

std::expected<AnimationClipData, std::string>
AnimationClipData::deserialize(std::span<std::byte const> Bytes)
{
    std::expected<SerdeADT, std::string> Root = impl::parseAdt(Bytes);
    if (!Root) {
        return std::unexpected("clip deserialize: " + Root.error());
    }

    std::expected<uint64_t, std::string> Version = impl::requireUintField(*Root, "version");
    if (!Version) {
        return std::unexpected(std::move(Version.error()));
    }
    if (*Version != ClipSchemaVersion) {
        return std::unexpected("clip deserialize: unsupported schema version "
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
        std::string Error = "clip deserialize: ";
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
        return std::unexpected("clip deserialize: duration must be finite and non-negative");
    }

    AnimationClipData Out;
    Out.Name = std::move(*Name);
    Out.Duration = static_cast<float>(*Duration);

    Out.Channels.reserve((*Channels)->size());
    for (SerdeADT const& ChannelNode : **Channels) {
        std::expected<BoneChannel, std::string> Channel = channelFromAdt(ChannelNode);
        if (!Channel) {
            return std::unexpected(std::move(Channel.error()));
        }
        Out.Channels.push_back(std::move(*Channel));
    }

    Out.Events.reserve((*Events)->size());
    for (SerdeADT const& EventNode : **Events) {
        std::expected<EventKey, std::string> Event = eventFromAdt(EventNode);
        if (!Event) {
            return std::unexpected(std::move(Event.error()));
        }
        Out.Events.push_back(std::move(*Event));
    }
    return Out;
}

std::array<float, 3>
samplePosition(AnimationClipData const& Clip, uint32_t BoneIndex, float Time) noexcept
{
    BoneChannel const* Channel = findChannel(Clip, BoneIndex);
    if (!Channel || Channel->PositionKeys.empty() || !std::isfinite(Time)) {
        return {0.0f, 0.0f, 0.0f};
    }
    std::span<Keyframe3 const> Keys = Channel->PositionKeys;
    // 端点钳制: 区间外(含端点)直接取边界键, 杜绝外插
    if (Time <= Keys.front().Time) {
        Keyframe3 const& Key = Keys.front();
        return {Key.X, Key.Y, Key.Z};
    }
    if (Time >= Keys.back().Time) {
        Keyframe3 const& Key = Keys.back();
        return {Key.X, Key.Y, Key.Z};
    }
    size_t const Segment = locateSegmentInterior(Keys, Time);
    Keyframe3 const& A = Keys[Segment];
    Keyframe3 const& B = Keys[Segment + 1];
    float const Span = B.Time - A.Time;
    float const Alpha = Span > 0.0f ? (Time - A.Time) / Span : 0.0f;
    return {A.X + (B.X - A.X) * Alpha, A.Y + (B.Y - A.Y) * Alpha,
            A.Z + (B.Z - A.Z) * Alpha};
}

std::array<float, 4>
sampleRotation(AnimationClipData const& Clip, uint32_t BoneIndex, float Time) noexcept
{
    BoneChannel const* Channel = findChannel(Clip, BoneIndex);
    if (!Channel || Channel->RotationKeys.empty() || !std::isfinite(Time)) {
        return {0.0f, 0.0f, 0.0f, DefaultQuatW};
    }
    std::span<Keyframe4 const> Keys = Channel->RotationKeys;
    // 端点钳制: 区间外(含端点)直接取边界键, 杜绝外插
    if (Time <= Keys.front().Time) {
        Keyframe4 const& Key = Keys.front();
        return {Key.X, Key.Y, Key.Z, Key.W};
    }
    if (Time >= Keys.back().Time) {
        Keyframe4 const& Key = Keys.back();
        return {Key.X, Key.Y, Key.Z, Key.W};
    }
    size_t const Segment = locateSegmentInterior(Keys, Time);
    Keyframe4 const& A = Keys[Segment];
    Keyframe4 const& B = Keys[Segment + 1];
    float const Span = B.Time - A.Time;
    float const Alpha = Span > 0.0f ? (Time - A.Time) / Span : 0.0f;

    // 取最短弧: 点积为负时翻转一端(结果语义等价, 插值路径最短)
    float Dot = A.X * B.X + A.Y * B.Y + A.Z * B.Z + A.W * B.W;
    float const Sign = Dot < 0.0f ? -1.0f : 1.0f;
    Dot *= Sign;

    float X = A.X + (B.X * Sign - A.X) * Alpha;
    float Y = A.Y + (B.Y * Sign - A.Y) * Alpha;
    float Z = A.Z + (B.Z * Sign - A.Z) * Alpha;
    float W = A.W + (B.W * Sign - A.W) * Alpha;

    float const Length = std::sqrt(X * X + Y * Y + Z * Z + W * W);
    if (Length <= 1e-12f) {   // 两端近似相同: 回退首端
        return {A.X, A.Y, A.Z, A.W};
    }
    return {X / Length, Y / Length, Z / Length, W / Length};
}

} // namespace infra::skeleton
