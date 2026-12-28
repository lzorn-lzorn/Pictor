// ============================================================================
// SkeletonTests.cpp — 骨骼动画模块契约测试
// ============================================================================
//
// 覆盖: IR 序列化往返(SkeletonData/CharacterAsset/AnimationClipData) /
// 采样(lerp/nlerp) / 重定向 / 根运动提取 / 半精度量化往返 /
// RDP 关键帧消减 / 最小 glTF 翻译 / 角色聚合资产 codec 往返。

#include "TestHarness.hpp"

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/asset/skeleton/AnimationClipData.hpp>
#include <infra/asset/skeleton/AnimationTools.hpp>
#include <infra/asset/skeleton/CharacterAsset.hpp>
#include <infra/asset/skeleton/GltfTranslator.hpp>
#include <infra/asset/skeleton/SkeletonData.hpp>
#include <infra/asset/skeleton/SkinnedMeshData.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/common/Url.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

using namespace infra::skeleton;

namespace {

std::vector<std::byte> ToBytes(std::string_view Text)
{
    std::vector<std::byte> Bytes(Text.size());
    for (size_t Index = 0; Index < Text.size(); ++Index) {
        Bytes[Index] = static_cast<std::byte>(Text[Index]);
    }
    return Bytes;
}

/** @brief 生成 3 骨骼骨架 + 1 蒙皮网格 + 1 剪辑的角色(测试共用)。 */
CharacterAsset makeSampleCharacter()
{
    CharacterAsset Character;
    Character.Skeleton.Name = "sample";
    Character.Skeleton.BoneNames = {"hips", "spine", "head"};
    Character.Skeleton.Parents = {-1, 0, 1};
    Character.Skeleton.BindPoses = {
        BonePose{},
        BonePose{0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f},
        BonePose{0.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f},
    };

    SkinnedMeshData Mesh;
    Mesh.Positions = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
    Mesh.Normals = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
    Mesh.Uvs = {0, 0, 1, 0, 1, 1, 0, 1};
    Mesh.Indices = {0, 1, 2, 0, 2, 3};
    Mesh.BoneIndices = {0u, 0u, 1u, 1u};
    Mesh.BoneWeights = {1, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0};
    Character.Meshes.push_back(std::move(Mesh));

    AnimationClipData Clip;
    Clip.Name = "idle";
    Clip.Duration = 1.0f;
    BoneChannel Channel;
    Channel.BoneIndex = 1;
    Channel.PositionKeys = {Keyframe3{0.0f, 0.0f, 0.0f, 0.0f},
                            Keyframe3{1.0f, 0.0f, 1.0f, 0.0f}};
    Channel.RotationKeys = {Keyframe4{0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
                            Keyframe4{1.0f, 0.0f, 0.0f, 0.0f, 1.0f}};
    Clip.Channels.push_back(std::move(Channel));
    Clip.Events.push_back(EventKey{0.5f, "step"});
    Character.Clips.push_back(std::move(Clip));
    return Character;
}

// ========================= glTF 测试夹具 =========================

std::string base64Encode(std::span<uint8_t const> Data)
{
    static constexpr char Table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string Out;
    Out.reserve((Data.size() + 2) / 3 * 4);
    for (size_t Index = 0; Index < Data.size(); Index += 3) {
        uint32_t const Value = static_cast<uint32_t>(Data[Index]) << 16
                             | (Index + 1 < Data.size() ? static_cast<uint32_t>(Data[Index + 1]) << 8 : 0u)
                             | (Index + 2 < Data.size() ? static_cast<uint32_t>(Data[Index + 2]) : 0u);
        Out.push_back(Table[(Value >> 18) & 63u]);
        Out.push_back(Table[(Value >> 12) & 63u]);
        Out.push_back(Index + 1 < Data.size() ? Table[(Value >> 6) & 63u] : '=');
        Out.push_back(Index + 2 < Data.size() ? Table[Value & 63u] : '=');
    }
    return Out;
}

/**
 * @brief 最小 glTF 2.0 文本: 2 关节皮肤 + 4 顶点蒙皮 quad + 2 键动画。
 *        全部二进制经 base64 data URI 内嵌(不依赖外部文件)。
 */
std::string makeMinimalGltf()
{
    std::vector<uint8_t> Buffer;
    auto PutU8 = [&](uint8_t Value) { Buffer.push_back(Value); };
    auto PutU16 = [&](uint16_t Value) {
        Buffer.push_back(static_cast<uint8_t>(Value & 0xFFu));
        Buffer.push_back(static_cast<uint8_t>(Value >> 8));
    };
    auto PutU32 = [&](uint32_t Value) {
        for (uint32_t Shift = 0; Shift < 32; Shift += 8) {
            Buffer.push_back(static_cast<uint8_t>(Value >> Shift));
        }
    };
    auto PutF32 = [&](float Value) {
        uint32_t Bits = 0;
        std::memcpy(&Bits, &Value, sizeof(Bits));
        PutU32(Bits);
    };

    // —— 布局(4 字节对齐): 0 POSITION(48) 48 NORMAL(48) 96 TEXCOORD(32)
    //    128 JOINTS(16) 144 WEIGHTS(64) 208 indices(12) 220 input(8)
    //    228 output(24) 252 inverseBindMatrices(128) ——
    float const QuadPositions[12] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
    float const QuadNormals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
    float const QuadUvs[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    uint16_t const QuadIndices[6] = {0, 1, 2, 0, 2, 3};
    float const AnimInput[2] = {0.0f, 1.0f};
    float const AnimOutput[6] = {0, 0, 0, 0, 1, 0};

    for (float Value : QuadPositions) {
        PutF32(Value);
    }
    for (float Value : QuadNormals) {
        PutF32(Value);
    }
    for (float Value : QuadUvs) {
        PutF32(Value);
    }
    for (uint32_t Vertex = 0; Vertex < 4; ++Vertex) {   // JOINTS_0: 全 0
        PutU8(0);
        PutU8(0);
        PutU8(0);
        PutU8(0);
    }
    for (uint32_t Vertex = 0; Vertex < 4; ++Vertex) {   // WEIGHTS_0: (1,0,0,0)
        PutF32(1.0f);
        PutF32(0.0f);
        PutF32(0.0f);
        PutF32(0.0f);
    }
    for (uint16_t Index : QuadIndices) {
        PutU16(Index);
    }
    for (float Value : AnimInput) {
        PutF32(Value);
    }
    for (float Value : AnimOutput) {
        PutF32(Value);
    }
    for (uint32_t Matrix = 0; Matrix < 2; ++Matrix) {   // 2 个单位 mat4
        for (uint32_t Component = 0; Component < 16; ++Component) {
            PutF32(Component % 5 == 0 ? 1.0f : 0.0f);
        }
    }

    std::string Json;
    Json += "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,";
    Json += "\"scenes\":[{\"nodes\":[0]}],";
    Json += "\"nodes\":[{\"name\":\"root\",\"skin\":0,\"mesh\":0,\"children\":[1]},"
            "{\"name\":\"bone1\"}],";
    Json += "\"skins\":[{\"joints\":[0,1],\"inverseBindMatrices\":8}],";
    Json += "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
            "\"NORMAL\":1,\"TEXCOORD_0\":2,\"JOINTS_0\":3,\"WEIGHTS_0\":4},"
            "\"indices\":5}]}],";
    Json += "\"animations\":[{\"name\":\"walk\",\"samplers\":[{\"input\":6,"
            "\"output\":7,\"interpolation\":\"LINEAR\"}],\"channels\":[{\"sampler\":0,"
            "\"target\":{\"node\":1,\"path\":\"translation\"}}]}],";
    Json += "\"buffers\":[{\"byteLength\":" + std::to_string(Buffer.size())
          + ",\"uri\":\"data:application/octet-stream;base64,"
          + base64Encode(Buffer) + "\"}],";
    Json += "\"bufferViews\":["
            "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
            "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
            "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
            "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":16},"
            "{\"buffer\":0,\"byteOffset\":144,\"byteLength\":64},"
            "{\"buffer\":0,\"byteOffset\":208,\"byteLength\":12},"
            "{\"buffer\":0,\"byteOffset\":220,\"byteLength\":8},"
            "{\"buffer\":0,\"byteOffset\":228,\"byteLength\":24},"
            "{\"buffer\":0,\"byteOffset\":252,\"byteLength\":128}],";
    Json += "\"accessors\":["
            "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
            "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
            "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
            "{\"bufferView\":3,\"componentType\":5121,\"count\":4,\"type\":\"VEC4\"},"
            "{\"bufferView\":4,\"componentType\":5126,\"count\":4,\"type\":\"VEC4\"},"
            "{\"bufferView\":5,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"},"
            "{\"bufferView\":6,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\"},"
            "{\"bufferView\":7,\"componentType\":5126,\"count\":2,\"type\":\"VEC3\"},"
            "{\"bufferView\":8,\"componentType\":5126,\"count\":2,\"type\":\"MAT4\"}]}";
    return Json;
}

} // namespace

// ========================= IR 序列化往返 =========================

TEST_CASE(SkeletonDataSerializeRoundTrip)
{
    CharacterAsset const Character = makeSampleCharacter();
    SkeletonData const& Skeleton = Character.Skeleton;

    std::expected<std::vector<std::byte>, std::string> Blob = Skeleton.serialize();
    REQUIRE(Blob.has_value());
    std::printf("       [skeleton blob size] %zu\n", Blob->size());

    std::expected<SkeletonData, std::string> Round = SkeletonData::deserialize(*Blob);
    REQUIRE(Round.has_value());
    CHECK_EQ(Round->Name, Skeleton.Name);
    CHECK_EQ(Round->BoneNames, Skeleton.BoneNames);
    CHECK_EQ(Round->Parents, Skeleton.Parents);
    CHECK_EQ(Round->BindPoses, Skeleton.BindPoses);
    CHECK(Round->isValid());
    CHECK_EQ(Round->findBone("spine"), std::optional<uint32_t>{1});
    CHECK_EQ(Round->findBone("missing"), std::nullopt);

    // 拒收路径: 坏字节 / 结构不一致
    CHECK(!SkeletonData::deserialize(ToBytes("not-a-skeleton")).has_value());
    SkeletonData Bad = Skeleton;
    Bad.Parents.pop_back();
    CHECK(!Bad.serialize().has_value());
    CHECK(!Bad.isValid());
}

TEST_CASE(CharacterAssetSerializeRoundTrip)
{
    CharacterAsset const Character = makeSampleCharacter();

    std::expected<std::vector<std::byte>, std::string> Blob = Character.serialize();
    REQUIRE(Blob.has_value());
    std::printf("       [character blob size] %zu\n", Blob->size());

    std::expected<CharacterAsset, std::string> Round = CharacterAsset::deserialize(*Blob);
    REQUIRE(Round.has_value());
    CHECK_EQ(Round->Skeleton.Name, Character.Skeleton.Name);
    CHECK_EQ(Round->Skeleton.BoneNames, Character.Skeleton.BoneNames);
    CHECK_EQ(Round->Skeleton.Parents, Character.Skeleton.Parents);
    CHECK_EQ(Round->Skeleton.BindPoses, Character.Skeleton.BindPoses);
    CHECK_EQ(Round->Meshes.size(), Character.Meshes.size());
    CHECK_EQ(Round->Meshes[0].Positions, Character.Meshes[0].Positions);
    CHECK_EQ(Round->Meshes[0].Normals, Character.Meshes[0].Normals);
    CHECK_EQ(Round->Meshes[0].Uvs, Character.Meshes[0].Uvs);
    CHECK_EQ(Round->Meshes[0].Indices, Character.Meshes[0].Indices);
    CHECK_EQ(Round->Meshes[0].BoneIndices, Character.Meshes[0].BoneIndices);
    CHECK_EQ(Round->Meshes[0].BoneWeights, Character.Meshes[0].BoneWeights);
    CHECK_EQ(Round->Clips.size(), Character.Clips.size());
    CHECK_EQ(Round->Clips[0].Name, Character.Clips[0].Name);
    CHECK_EQ(Round->Clips[0].Channels, Character.Clips[0].Channels);
    CHECK_EQ(Round->Clips[0].Events, Character.Clips[0].Events);

    CHECK(!CharacterAsset::deserialize(ToBytes("garbage")).has_value());
}

TEST_CASE(AnimationClipDataSerializeRoundTrip)
{
    AnimationClipData Clip;
    Clip.Name = "run-cycle";
    Clip.Duration = 2.5f;
    BoneChannel ChannelA;
    ChannelA.BoneIndex = 0;
    ChannelA.PositionKeys = {Keyframe3{0.0f, 0.0f, 0.0f, 0.0f},
                             Keyframe3{1.0f, 1.0f, 0.0f, 0.0f},
                             Keyframe3{2.0f, 2.0f, 1.0f, 0.0f}};
    ChannelA.RotationKeys = {Keyframe4{0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
                             Keyframe4{2.0f, 0.0f, 0.7f, 0.0f, 0.7f}};
    ChannelA.ScaleKeys = {Keyframe3{0.0f, 1.0f, 1.0f, 1.0f},
                          Keyframe3{2.0f, 1.5f, 1.0f, 1.0f}};
    Clip.Channels.push_back(ChannelA);
    Clip.Events = {EventKey{0.25f, "foot-down"}, EventKey{1.75f, "foot-up"}};

    std::expected<std::vector<std::byte>, std::string> Blob = Clip.serialize();
    REQUIRE(Blob.has_value());

    std::expected<AnimationClipData, std::string> Round =
        AnimationClipData::deserialize(*Blob);
    REQUIRE(Round.has_value());
    CHECK_EQ(Round->Name, Clip.Name);
    CHECK_EQ(Round->Duration, Clip.Duration);
    CHECK_EQ(Round->Channels, Clip.Channels);
    CHECK_EQ(Round->Events, Clip.Events);

    CHECK(!AnimationClipData::deserialize(ToBytes("garbage")).has_value());
}

// ========================= 采样 =========================

TEST_CASE(SamplePositionAndRotation)
{
    AnimationClipData Clip;
    BoneChannel Channel;
    Channel.BoneIndex = 0;
    Channel.PositionKeys = {Keyframe3{0.0f, 0.0f, 0.0f, 0.0f},
                            Keyframe3{1.0f, 4.0f, 8.0f, 0.0f}};
    Channel.RotationKeys = {Keyframe4{0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
                            Keyframe4{1.0f, 0.0f, 1.0f, 0.0f, 0.0f}};
    Clip.Channels.push_back(Channel);

    // t = 0 / 0.5 / 1: 端点精确, 中点 = 两端平均(位置)/归一化中点(旋转)
    std::array<float, 3> const P0 = samplePosition(Clip, 0, 0.0f);
    CHECK_EQ(P0, (std::array<float, 3>{0.0f, 0.0f, 0.0f}));
    std::array<float, 3> const P05 = samplePosition(Clip, 0, 0.5f);
    CHECK_EQ(P05, (std::array<float, 3>{2.0f, 4.0f, 0.0f}));
    std::array<float, 3> const P1 = samplePosition(Clip, 0, 1.0f);
    CHECK_EQ(P1, (std::array<float, 3>{4.0f, 8.0f, 0.0f}));

    std::array<float, 4> const Q0 = sampleRotation(Clip, 0, 0.0f);
    CHECK_EQ(Q0, (std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}));
    std::array<float, 4> const Q1 = sampleRotation(Clip, 0, 1.0f);
    CHECK_EQ(Q1, (std::array<float, 4>{0.0f, 1.0f, 0.0f, 0.0f}));
    std::array<float, 4> const Q05 = sampleRotation(Clip, 0, 0.5f);
    float const Half = std::sqrt(0.5f);
    CHECK(std::fabs(Q05[0]) < 1e-6f);
    CHECK(std::fabs(Q05[1] - Half) < 1e-6f);
    CHECK(std::fabs(Q05[2]) < 1e-6f);
    CHECK(std::fabs(Q05[3] - Half) < 1e-6f);

    // 区间外钳制 + 无通道缺省
    CHECK_EQ(samplePosition(Clip, 0, -1.0f), P0);
    CHECK_EQ(samplePosition(Clip, 0, 99.0f), P1);
    CHECK_EQ(sampleRotation(Clip, 0, -1.0f), Q0);
    CHECK_EQ(sampleRotation(Clip, 0, 99.0f), Q1);
    CHECK_EQ(sampleRotation(Clip, 7, 0.5f), (std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}));
    CHECK_EQ(samplePosition(Clip, 7, 0.5f), (std::array<float, 3>{0.0f, 0.0f, 0.0f}));
}

// ========================= 重定向 =========================

TEST_CASE(RetargetRemapsAndDropsUnmapped)
{
    AnimationClipData Clip;
    Clip.Name = "source";
    for (uint32_t Bone = 0; Bone < 3; ++Bone) {
        BoneChannel Channel;
        Channel.BoneIndex = Bone;
        Channel.PositionKeys.push_back(Keyframe3{0.0f, static_cast<float>(Bone), 0.0f, 0.0f});
        Clip.Channels.push_back(std::move(Channel));
    }

    RetargetProfile Profile;
    Profile.Name = "slim";
    Profile.BoneMap = {{1, 0}};   // 源骨骼 1 → 目标骨骼 0

    AnimationClipData const Out = doRetarget(Clip, Profile);
    CHECK_EQ(Out.Name, "source");
    CHECK_EQ(Out.Channels.size(), size_t{1});
    CHECK_EQ(Out.Channels[0].BoneIndex, uint32_t{0});
    CHECK_EQ(Out.Channels[0].PositionKeys.size(), size_t{1});
    CHECK_EQ(Out.Channels[0].PositionKeys[0].X, 1.0f);   // 来自源骨骼 1 的键

    // 空映射 → 全部丢弃
    RetargetProfile Empty;
    Empty.Name = "empty";
    CHECK_EQ(doRetarget(Clip, Empty).Channels.size(), size_t{0});
}

// ========================= 根运动 =========================

TEST_CASE(ExtractRootMotionMovesTranslationTrack)
{
    AnimationClipData Clip;
    Clip.Name = "run";
    BoneChannel Root;
    Root.BoneIndex = 2;
    Root.PositionKeys = {Keyframe3{0.0f, 0.0f, 0.0f, 0.0f},
                         Keyframe3{1.0f, 1.0f, 0.0f, 0.0f}};
    Root.RotationKeys = {Keyframe4{0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
                         Keyframe4{1.0f, 0.0f, 0.0f, 0.0f, 1.0f}};
    BoneChannel Other;
    Other.BoneIndex = 5;
    Other.PositionKeys = {Keyframe3{0.0f, 0.0f, 0.0f, 0.0f},
                          Keyframe3{1.0f, 0.0f, 1.0f, 0.0f}};
    Clip.Channels = {Root, Other};

    std::expected<std::pair<AnimationClipData, MotionTrack>, std::string> Result =
        extractRootMotion(Clip, 2);
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->second.PositionKeys, Root.PositionKeys);   // 轨 = 摘除的键
    CHECK(Result->second.RotationKeys.empty());
    CHECK_EQ(Result->first.Channels.size(), size_t{2});
    CHECK(Result->first.Channels[0].PositionKeys.empty());      // 根平移已摘除
    CHECK_EQ(Result->first.Channels[0].RotationKeys.size(), size_t{2});   // 旋转保留
    CHECK_EQ(Result->first.Channels[1].PositionKeys.size(), size_t{2});   // 其余通道不动

    // 无根通道 → 错误
    std::expected<std::pair<AnimationClipData, MotionTrack>, std::string> Missing =
        extractRootMotion(Clip, 99);
    CHECK(!Missing.has_value());
}

// ========================= 量化 =========================

TEST_CASE(Float16ConversionBasics)
{
    CHECK_EQ(halfToFloat(floatToHalf(0.0f)), 0.0f);
    CHECK_EQ(halfToFloat(floatToHalf(-0.0f)), -0.0f);
    CHECK_EQ(halfToFloat(floatToHalf(1.0f)), 1.0f);
    CHECK_EQ(halfToFloat(floatToHalf(-2.5f)), -2.5f);
    CHECK_EQ(halfToFloat(floatToHalf(0.25f)), 0.25f);
    CHECK_EQ(halfToFloat(floatToHalf(65504.0f)), 65504.0f);   // half 最大值
    // 尾数舍入进位回归: 0.499918 的尾数域进位曾被指数位吞掉(得 0.25)
    CHECK_EQ(halfToFloat(floatToHalf(0.499918f)), 0.5f);
    CHECK_EQ(halfToFloat(floatToHalf(0.9999f)), 1.0f);
    CHECK_EQ(halfToFloat(floatToHalf(0.99951172f)), 0.99951172f);   // 进位边界下方: 原样
    CHECK(std::isinf(halfToFloat(floatToHalf(1e30f))));       // 溢出 → +inf
    CHECK_EQ(floatToHalf(1e-30f), uint16_t{0});               // 下溢 → +0
    CHECK(std::isnan(halfToFloat(floatToHalf(std::numeric_limits<float>::quiet_NaN()))));
}

TEST_CASE(QuantizeDequantizeRoundTrip)
{
    AnimationClipData Clip;
    Clip.Name = "quantize-me";
    Clip.Duration = 1.0f;
    BoneChannel Channel;
    Channel.BoneIndex = 3;
    for (int32_t Index = 0; Index <= 10; ++Index) {
        float const Time = static_cast<float>(Index) * 0.1f;
        float const HalfAngle = Time * 1.5f * 0.5f;
        Channel.PositionKeys.push_back(Keyframe3{
            Time, std::sin(Time) * 3.0f, std::cos(Time) * 2.0f, Time * 0.5f});
        Channel.RotationKeys.push_back(Keyframe4{
            Time, std::sin(HalfAngle) * 0.8f, 0.0f, std::sin(HalfAngle) * 0.6f,
            std::cos(HalfAngle)});
        Channel.ScaleKeys.push_back(Keyframe3{
            Time, 1.0f + 0.1f * std::sin(Time), 1.0f, 1.0f});
    }
    Clip.Channels.push_back(std::move(Channel));
    Clip.Events.push_back(EventKey{0.5f, "hit"});

    QuantizedClip const Quantized = quantizeClip(Clip);
    AnimationClipData const Back = dequantizeClip(Quantized);

    CHECK_EQ(Back.Name, Clip.Name);
    CHECK_EQ(Back.Duration, Clip.Duration);
    CHECK_EQ(Back.Channels.size(), Clip.Channels.size());
    CHECK_EQ(Back.Events, Clip.Events);
    CHECK_EQ(Back.Channels[0].PositionKeys.size(), Clip.Channels[0].PositionKeys.size());
    CHECK_EQ(Back.Channels[0].RotationKeys.size(), Clip.Channels[0].RotationKeys.size());

    float MaxPositionError = 0.0f;
    float MaxRotationError = 0.0f;
    float MaxScaleError = 0.0f;
    for (size_t Key = 0; Key < Clip.Channels[0].PositionKeys.size(); ++Key) {
        Keyframe3 const& A = Clip.Channels[0].PositionKeys[Key];
        Keyframe3 const& B = Back.Channels[0].PositionKeys[Key];
        CHECK_EQ(A.Time, B.Time);
        MaxPositionError = std::max({MaxPositionError, std::fabs(A.X - B.X),
                                     std::fabs(A.Y - B.Y), std::fabs(A.Z - B.Z)});
        Keyframe3 const& SA = Clip.Channels[0].ScaleKeys[Key];
        Keyframe3 const& SB = Back.Channels[0].ScaleKeys[Key];
        MaxScaleError = std::max({MaxScaleError, std::fabs(SA.X - SB.X),
                                  std::fabs(SA.Y - SB.Y), std::fabs(SA.Z - SB.Z)});
    }
    for (size_t Key = 0; Key < Clip.Channels[0].RotationKeys.size(); ++Key) {
        Keyframe4 const& A = Clip.Channels[0].RotationKeys[Key];
        Keyframe4 const& B = Back.Channels[0].RotationKeys[Key];
        CHECK_EQ(A.Time, B.Time);
        MaxRotationError = std::max({MaxRotationError, std::fabs(A.X - B.X),
                                     std::fabs(A.Y - B.Y), std::fabs(A.Z - B.Z),
                                     std::fabs(A.W - B.W)});
    }
    std::printf("       [quantize max error] pos %.6f rot %.6f scale %.6f\n",
                MaxPositionError, MaxRotationError, MaxScaleError);
    CHECK(MaxPositionError < 1e-2f);
    CHECK(MaxRotationError < 1e-2f);
    CHECK(MaxScaleError < 1e-2f);
}

TEST_CASE(QuantizedClipSerializeRoundTrip)
{
    AnimationClipData const Clip = makeSampleCharacter().Clips[0];
    QuantizedClip const Quantized = quantizeClip(Clip);

    std::expected<std::vector<std::byte>, std::string> Blob = Quantized.serialize();
    REQUIRE(Blob.has_value());

    std::expected<QuantizedClip, std::string> Round = QuantizedClip::deserialize(*Blob);
    REQUIRE(Round.has_value());
    CHECK_EQ(Round->Name, Quantized.Name);
    CHECK_EQ(Round->Duration, Quantized.Duration);
    CHECK_EQ(Round->Channels.size(), Quantized.Channels.size());
    CHECK_EQ(Round->Channels[0].BoneIndex, Quantized.Channels[0].BoneIndex);
    CHECK_EQ(Round->Channels[0].PositionKeys, Quantized.Channels[0].PositionKeys);
    CHECK_EQ(Round->Channels[0].RotationKeys, Quantized.Channels[0].RotationKeys);
    CHECK_EQ(Round->Channels[0].ScaleKeys, Quantized.Channels[0].ScaleKeys);
    CHECK_EQ(Round->Events, Quantized.Events);

    // 非法四元编码(Dropped ≥ 4)被反序列化拒绝
    QuantizedClip Bad = Quantized;
    Bad.Channels[0].RotationKeys[0].Dropped = 9;
    std::expected<std::vector<std::byte>, std::string> const BadBlob = Bad.serialize();
    if (BadBlob.has_value()) {
        CHECK(!QuantizedClip::deserialize(*BadBlob).has_value());
    }
}

// ========================= 关键帧消减 =========================

TEST_CASE(ReduceKeysCollinearPath)
{
    AnimationClipData Clip;
    Clip.Name = "collinear";
    BoneChannel Channel;
    Channel.BoneIndex = 0;
    // 轴向共线点: 到 (0,0,0)→(1,1,0) 线段的垂直距离在 float32 中严格为 0
    // (分量只有单一坐标轴参与, 无乘积累加舍入), 保证 ε=0 判等语义可验证
    for (int32_t Index = 0; Index <= 20; ++Index) {
        float const Time = static_cast<float>(Index) * 0.05f;
        Channel.PositionKeys.push_back(Keyframe3{Time, Time, 0.0f, 0.0f});
    }
    Clip.Channels.push_back(Channel);
    Clip.Duration = 1.0f;

    AnimationClipData const Reduced = reduceKeys(Clip, 0.01f, 0.01f);
    REQUIRE(Reduced.Channels.size() == 1);
    std::vector<Keyframe3> const& Keys = Reduced.Channels[0].PositionKeys;
    CHECK(Keys.size() < Clip.Channels[0].PositionKeys.size());
    CHECK_EQ(Keys.size(), size_t{2});   // 共线中间点全部消去
    CHECK_EQ(Keys.front().Time, 0.0f);  // 端点保留
    CHECK_EQ(Keys.back().Time, 1.0f);
    CHECK_EQ(Reduced.Duration, Clip.Duration);
    CHECK_EQ(Reduced.Name, Clip.Name);

    // 消减后按原键时间重采样: 最大偏差 ≤ 容差 * 1.5
    float MaxDeviation = 0.0f;
    for (Keyframe3 const& Key : Clip.Channels[0].PositionKeys) {
        std::array<float, 3> const Sample = samplePosition(Reduced, 0, Key.Time);
        MaxDeviation = std::max({MaxDeviation, std::fabs(Sample[0] - Key.X),
                                 std::fabs(Sample[1] - Key.Y),
                                 std::fabs(Sample[2] - Key.Z)});
    }
    CHECK(MaxDeviation <= 0.01f * 1.5f);

    // 容差 0: 中间点距离严格为 0 → 仍全部消去(端点保留)
    AnimationClipData const ZeroTolerance = reduceKeys(Clip, 0.0f, 0.0f);
    CHECK_EQ(ZeroTolerance.Channels[0].PositionKeys.size(), size_t{2});
}

// ========================= glTF 翻译 =========================

TEST_CASE(GltfTranslatorHandlesExtensionAndMagic)
{
    GltfTranslator Translator;
    std::vector<std::byte> const Bytes = ToBytes("{}");
    std::span<std::byte const> const Head(Bytes.data(), Bytes.size());
    CHECK(Translator.handles(infra::Url::fromFile("char.gltf"), Head));
    CHECK(Translator.handles(infra::Url::fromFile("char.GLTF"), Head));
    CHECK(Translator.handles(infra::Url::fromFile("char.glb"), Head));
    CHECK(!Translator.handles(infra::Url::fromFile("char.obj"), Head));
    CHECK(!Translator.handles(infra::Url::fromFile("char"), Head));
    std::byte const Magic[4] = {std::byte{0x67}, std::byte{0x6C}, std::byte{0x54},
                                std::byte{0x46}};
    CHECK(Translator.handles(infra::Url::fromFile("noext"), Magic));
    CHECK_EQ(Translator.getTranslatorId(), "gltf.character");
    CHECK_EQ(Translator.version(), uint32_t{1});
}

TEST_CASE(GltfTranslateMinimalCharacter)
{
    std::string const Json = makeMinimalGltf();
    std::vector<std::byte> const Bytes = ToBytes(Json);
    infra::Url const Source = infra::Url::fromFile("minimal-character.gltf");

    GltfTranslator Translator;
    infra::asset::ImportSettings const Settings = infra::asset::ImportSettings::defaults();
    infra::asset::ResourceLimits Limits;
    std::vector<std::string> Diagnostics;
    std::stop_source StopSource;
    infra::asset::TranslateContext const Context{Settings, Limits, StopSource.get_token(),
                                                 Diagnostics};

    std::expected<infra::asset::Asset, infra::asset::ImportError> const Result =
        Translator.translate(Source, Bytes, Context);
    if (!Result) {
        std::printf("       [translate error] %s\n", Result.error().Message.c_str());
    }
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->type(), infra::asset::EAssetType::Skeleton);

    std::expected<CharacterAsset, std::string> const Character =
        CharacterAsset::deserialize(Result->bytes());
    REQUIRE(Character.has_value());

    // 骨架: 2 关节, 层级 root → bone1
    CHECK_EQ(Character->Skeleton.BoneNames.size(), size_t{2});
    CHECK_EQ(Character->Skeleton.BoneNames[0], "root");
    CHECK_EQ(Character->Skeleton.BoneNames[1], "bone1");
    CHECK_EQ(Character->Skeleton.Parents[0], int32_t{-1});
    CHECK_EQ(Character->Skeleton.Parents[1], int32_t{0});

    // 网格: 4 顶点 / 6 索引 / 关节与权重行数一致
    CHECK_EQ(Character->Meshes.size(), size_t{1});
    CHECK_EQ(Character->Meshes[0].vertexCount(), size_t{4});
    CHECK_EQ(Character->Meshes[0].Positions.size(), size_t{12});
    CHECK_EQ(Character->Meshes[0].Indices.size(), size_t{6});
    CHECK_EQ(Character->Meshes[0].BoneIndices.size(), size_t{4});
    CHECK_EQ(Character->Meshes[0].BoneWeights.size(), size_t{16});
    CHECK_EQ(Character->Meshes[0].BoneWeights[0], 1.0f);

    // 动画: 1 剪辑, 时长 = 最大键时间, 目标 = 骨骼 1
    CHECK_EQ(Character->Clips.size(), size_t{1});
    CHECK_EQ(Character->Clips[0].Name, "walk");
    CHECK(std::fabs(Character->Clips[0].Duration - 1.0f) < 1e-6f);
    CHECK_EQ(Character->Clips[0].Channels.size(), size_t{1});
    CHECK_EQ(Character->Clips[0].Channels[0].BoneIndex, uint32_t{1});
    CHECK_EQ(Character->Clips[0].Channels[0].PositionKeys.size(), size_t{2});
    std::array<float, 3> const Mid = samplePosition(Character->Clips[0], 1, 0.5f);
    CHECK(std::fabs(Mid[0]) < 1e-6f);
    CHECK(std::fabs(Mid[1] - 0.5f) < 1e-6f);
    CHECK(std::fabs(Mid[2]) < 1e-6f);

    // 上限遵守: 收紧 MaxSourceBytes → LimitExceeded
    infra::asset::ResourceLimits Tight = Limits;
    Tight.MaxSourceBytes = 32;
    infra::asset::TranslateContext const TightContext{Settings, Tight,
                                                      StopSource.get_token(), Diagnostics};
    std::expected<infra::asset::Asset, infra::asset::ImportError> const Limited =
        Translator.translate(Source, Bytes, TightContext);
    CHECK(!Limited.has_value());
    CHECK_EQ(Limited.error().Code, infra::asset::EImportErrorCode::LimitExceeded);

    // 空输入 → InvalidInput
    std::vector<std::byte> const EmptyBytes;
    std::expected<infra::asset::Asset, infra::asset::ImportError> const Empty =
        Translator.translate(Source, EmptyBytes, Context);
    CHECK(!Empty.has_value());
    CHECK_EQ(Empty.error().Code, infra::asset::EImportErrorCode::InvalidInput);
}

// ========================= codec =========================

TEST_CASE(CharacterAssetCodecRoundTrip)
{
    infra::asset::AssetCodecRegistry& Codecs = infra::asset::AssetCodecRegistry::instance();
    infra::asset::TranslatorRegistry Translators;
    registerSkeletonAssetIntegration(Translators, Codecs);
    CHECK_EQ(Translators.size(), size_t{1});
    CHECK(Codecs.find(infra::asset::EAssetType::Skeleton) != nullptr);

    CharacterAsset const Character = makeSampleCharacter();
    std::expected<std::vector<std::byte>, std::string> const Blob = Character.serialize();
    REQUIRE(Blob.has_value());

    infra::Url const UrlValue = infra::Url::fromFile("unit.character");
    infra::asset::Asset const Loaded =
        infra::asset::Asset::fromBytes(UrlValue, infra::asset::EAssetType::Skeleton, *Blob);
    CHECK_EQ(Loaded.type(), infra::asset::EAssetType::Skeleton);

    CharacterAsset const* Decoded = Loaded.as<CharacterAsset>();
    REQUIRE(Decoded != nullptr);
    CHECK_EQ(Decoded->Skeleton.BoneNames, Character.Skeleton.BoneNames);
    CHECK_EQ(Decoded->Skeleton.Parents, Character.Skeleton.Parents);
    CHECK_EQ(Decoded->Skeleton.BindPoses, Character.Skeleton.BindPoses);
    CHECK_EQ(Decoded->Meshes.size(), Character.Meshes.size());
    CHECK_EQ(Decoded->Meshes[0].Positions, Character.Meshes[0].Positions);
    CHECK_EQ(Decoded->Clips.size(), Character.Clips.size());
    CHECK_EQ(Decoded->Clips[0].Channels, Character.Clips[0].Channels);

    // 反向: fromNative → 编码 → 解码(同一注册表)
    std::expected<infra::asset::Asset, std::string> const Native =
        infra::asset::Asset::fromNative<CharacterAsset>(
            UrlValue, infra::asset::EAssetType::Skeleton, Character);
    REQUIRE(Native.has_value());
    CharacterAsset const* NativeDecoded = Native->as<CharacterAsset>();
    REQUIRE(NativeDecoded != nullptr);
    CHECK_EQ(NativeDecoded->Clips[0].Name, "idle");
}
