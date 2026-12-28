// AudioTests.cpp — 音频资产模块契约测试: WAV 构建/解析往返、拒收路径、
// AudioData serde 往返、翻译器认领/翻译、codec 直载往返.

#include "TestHarness.hpp"

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/asset/audiocook/AudioAssetBinding.hpp>
#include <infra/asset/audiocook/AudioData.hpp>
#include <infra/asset/audiocook/WavAudio.hpp>
#include <infra/asset/audiocook/WavTranslator.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/common/Url.hpp>
#include <infra/containers/Any.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace infra::audio;
using namespace infra::asset;

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr size_t SineFrames = 44100;   // 1 秒 @44100Hz

// ---- 小端组装辅助(构造畸形 WAV 用) ----

void pushU16LE(std::vector<std::byte>& Out, uint16_t Value)
{
    Out.push_back(static_cast<std::byte>(Value & 0xFFu));
    Out.push_back(static_cast<std::byte>(Value >> 8));
}

void pushU32LE(std::vector<std::byte>& Out, uint32_t Value)
{
    Out.push_back(static_cast<std::byte>(Value & 0xFFu));
    Out.push_back(static_cast<std::byte>((Value >> 8) & 0xFFu));
    Out.push_back(static_cast<std::byte>((Value >> 16) & 0xFFu));
    Out.push_back(static_cast<std::byte>(Value >> 24));
}

void pushFourCC(std::vector<std::byte>& Out, std::string_view Id)
{
    for (char const Ch : Id) {
        Out.push_back(static_cast<std::byte>(Ch));
    }
}

void pushF32LE(std::vector<std::byte>& Out, float Value)
{
    uint32_t Bits = 0;
    std::memcpy(&Bits, &Value, sizeof(Bits));
    pushU32LE(Out, Bits);
}

[[nodiscard]] int16_t readI16LE(std::vector<std::byte> const& Bytes, size_t Offset)
{
    return static_cast<int16_t>(std::to_integer<uint16_t>(Bytes[Offset])
           | (std::to_integer<uint16_t>(Bytes[Offset + 1]) << 8));
}

/** @brief 1 秒 440Hz 单声道 PCM16 正弦(幅度 0.3×32767)。 */
[[nodiscard]] AudioData makeSine440()
{
    AudioData Data;
    Data.Format = EAudioFormat::WavPcm16;
    Data.SampleRate = 44100;
    Data.Channels = 1;
    Data.PcmBytes.reserve(SineFrames * 2);
    for (size_t Frame = 0; Frame < SineFrames; ++Frame) {
        double const Phase = 2.0 * Pi * 440.0 * static_cast<double>(Frame) / 44100.0;
        int16_t const Sample = static_cast<int16_t>(0.3 * 32767.0 * std::sin(Phase));
        pushU16LE(Data.PcmBytes, static_cast<uint16_t>(Sample));
    }
    return Data;
}

/** @brief 音频集成装配(翻译器注册表 + codec 全局注册; 多次构造幂等)。 */
struct AudioFixture {
    TranslatorRegistry Translators;
    ImportSettings Settings{ImportSettings::defaults()};
    ResourceLimits Limits{};
    std::vector<std::string> Diagnostics;

    AudioFixture() { registerAudioAssetIntegration(Translators, AssetCodecRegistry::instance()); }

    [[nodiscard]] TranslateContext context()
    {
        return TranslateContext{Settings, Limits, std::stop_token{}, Diagnostics};
    }
};

} // namespace

// ---- WAV 构建/解析往返 ----

TEST_CASE(WavPcm16SineBuildParseRoundtrip)
{
    AudioData const Original = makeSine440();
    std::expected<std::vector<std::byte>, std::string> Built = buildWav(Original);
    REQUIRE(Built.has_value());
    CHECK_EQ(Built->size(), 44u + SineFrames * 2);

    std::expected<AudioData, std::string> Parsed = parseWav(*Built);
    REQUIRE(Parsed.has_value());
    CHECK_EQ(Parsed->Format, EAudioFormat::WavPcm16);
    CHECK_EQ(Parsed->SampleRate, 44100u);
    CHECK_EQ(Parsed->Channels, 1u);
    CHECK_EQ(Parsed->bytesPerSample(), size_t{2});
    CHECK_EQ(Parsed->frameCount(), SineFrames);
    CHECK_EQ(Parsed->PcmBytes.size(), Original.PcmBytes.size());
    CHECK(Parsed->PcmBytes == Original.PcmBytes);   // 往返字节精确

    // 抽查若干样本与数学预期一致(允许 1 LSB 舍入差)
    for (size_t const Frame : {size_t{0}, size_t{441}, size_t{882}, size_t{22050}, size_t{44099}}) {
        double const Phase = 2.0 * Pi * 440.0 * static_cast<double>(Frame) / 44100.0;
        int16_t const Expected = static_cast<int16_t>(0.3 * 32767.0 * std::sin(Phase));
        int16_t const Actual = readI16LE(Parsed->PcmBytes, Frame * 2);
        CHECK(std::abs(static_cast<int32_t>(Actual) - static_cast<int32_t>(Expected)) <= 1);
    }
}

TEST_CASE(WavPcm8Roundtrip)
{
    AudioData Data;
    Data.Format = EAudioFormat::WavPcm8;
    Data.SampleRate = 22050;
    Data.Channels = 2;
    Data.PcmBytes = {std::byte{0x80}, std::byte{0x81}, std::byte{0x7F}, std::byte{0x00},
                     std::byte{0x40}, std::byte{0xC0}, std::byte{0xFF}, std::byte{0x01}};

    std::expected<std::vector<std::byte>, std::string> Built = buildWav(Data);
    REQUIRE(Built.has_value());
    std::expected<AudioData, std::string> Parsed = parseWav(*Built);
    REQUIRE(Parsed.has_value());
    CHECK_EQ(Parsed->Format, EAudioFormat::WavPcm8);
    CHECK_EQ(Parsed->SampleRate, 22050u);
    CHECK_EQ(Parsed->Channels, 2u);
    CHECK_EQ(Parsed->bytesPerSample(), size_t{1});
    CHECK_EQ(Parsed->frameCount(), size_t{4});
    CHECK(Parsed->PcmBytes == Data.PcmBytes);
}

TEST_CASE(WavFloat32Roundtrip)
{
    AudioData Data;
    Data.Format = EAudioFormat::WavFloat32;
    Data.SampleRate = 48000;
    Data.Channels = 2;
    for (size_t Frame = 0; Frame < 8; ++Frame) {
        pushF32LE(Data.PcmBytes, Frame % 2 == 0 ? 1.0f : -1.0f);
        pushF32LE(Data.PcmBytes, Frame % 2 == 0 ? -1.0f : 1.0f);
    }

    std::expected<std::vector<std::byte>, std::string> Built = buildWav(Data);
    REQUIRE(Built.has_value());
    std::expected<AudioData, std::string> Parsed = parseWav(*Built);
    REQUIRE(Parsed.has_value());
    CHECK_EQ(Parsed->Format, EAudioFormat::WavFloat32);
    CHECK_EQ(Parsed->SampleRate, 48000u);
    CHECK_EQ(Parsed->Channels, 2u);
    CHECK_EQ(Parsed->bytesPerSample(), size_t{4});
    CHECK_EQ(Parsed->frameCount(), size_t{8});
    CHECK(Parsed->PcmBytes == Data.PcmBytes);
}

// ---- parseWav 拒收路径 ----

TEST_CASE(ParseWavRejectsTruncatedHeader)
{
    CHECK(!parseWav({}).has_value());
    std::vector<std::byte> const Four = {std::byte{'R'}, std::byte{'I'}, std::byte{'F'},
                                         std::byte{'F'}};
    CHECK(!parseWav(Four).has_value());
    std::vector<std::byte> const Eleven(11, std::byte{0});
    std::expected<AudioData, std::string> Result = parseWav(Eleven);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("offset") != std::string::npos);   // 错误带偏移上下文
}

TEST_CASE(ParseWavRejectsBadRiffMagic)
{
    std::vector<std::byte> Bytes;
    pushFourCC(Bytes, "RIFX");
    pushU32LE(Bytes, 36);
    pushFourCC(Bytes, "WAVE");
    std::expected<AudioData, std::string> Result = parseWav(Bytes);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("RIFF") != std::string::npos);
}

TEST_CASE(ParseWavRejectsDataBeforeFmt)
{
    // RIFF/WAVE 头 + data 在前 + fmt 在后 → 顺序异常显式拒绝
    std::vector<std::byte> Bytes;
    pushFourCC(Bytes, "RIFF");
    pushU32LE(Bytes, 40);   // 占位: 与总长一致(12+12+24 = 48)
    pushFourCC(Bytes, "WAVE");
    pushFourCC(Bytes, "data");
    pushU32LE(Bytes, 4);
    pushU32LE(Bytes, 0);    // 4 字节数据体
    pushFourCC(Bytes, "fmt ");
    pushU32LE(Bytes, 16);
    pushU16LE(Bytes, 1);
    pushU16LE(Bytes, 1);
    pushU32LE(Bytes, 44100);
    pushU32LE(Bytes, 88200);
    pushU16LE(Bytes, 2);
    pushU16LE(Bytes, 16);

    std::expected<AudioData, std::string> Result = parseWav(Bytes);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("data") != std::string::npos);
}

TEST_CASE(ParseWavRejectsUnsupportedFormatTag)
{
    // 手工写 format tag = 2(ADPCM)→ 显式拒绝
    std::vector<std::byte> Bytes;
    pushFourCC(Bytes, "RIFF");
    pushU32LE(Bytes, 36);
    pushFourCC(Bytes, "WAVE");
    pushFourCC(Bytes, "fmt ");
    pushU32LE(Bytes, 16);
    pushU16LE(Bytes, 2);   // ADPCM
    pushU16LE(Bytes, 1);
    pushU32LE(Bytes, 44100);
    pushU32LE(Bytes, 88200);
    pushU16LE(Bytes, 2);
    pushU16LE(Bytes, 16);
    pushFourCC(Bytes, "data");
    pushU32LE(Bytes, 0);

    std::expected<AudioData, std::string> Result = parseWav(Bytes);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("unsupported wav format tag") != std::string::npos);
}

TEST_CASE(ParseWavRejectsDataSizeExceedingFile)
{
    // data 声明 4096 字节, 实际只给 8 字节
    std::vector<std::byte> Bytes;
    pushFourCC(Bytes, "RIFF");
    pushU32LE(Bytes, 44);   // 总长 12+24+16 = 52 → RiffSize = 44
    pushFourCC(Bytes, "WAVE");
    pushFourCC(Bytes, "fmt ");
    pushU32LE(Bytes, 16);
    pushU16LE(Bytes, 1);
    pushU16LE(Bytes, 1);
    pushU32LE(Bytes, 44100);
    pushU32LE(Bytes, 88200);
    pushU16LE(Bytes, 2);
    pushU16LE(Bytes, 16);
    pushFourCC(Bytes, "data");
    pushU32LE(Bytes, 4096);
    for (size_t Index = 0; Index < 8; ++Index) {
        Bytes.push_back(std::byte{0});
    }

    std::expected<AudioData, std::string> Result = parseWav(Bytes);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("data") != std::string::npos);
    CHECK(Result.error().find("offset") != std::string::npos);
}

// ---- AudioData serde 往返 ----

TEST_CASE(AudioDataSerializeRoundtrip)
{
    AudioData const Original = makeSine440();
    std::expected<std::vector<std::byte>, std::string> Blob = Original.serialize();
    REQUIRE(Blob.has_value());

    std::expected<AudioData, std::string> Restored = AudioData::deserialize(*Blob);
    REQUIRE(Restored.has_value());
    CHECK_EQ(Restored->Format, Original.Format);
    CHECK_EQ(Restored->SampleRate, Original.SampleRate);
    CHECK_EQ(Restored->Channels, Original.Channels);
    CHECK(Restored->PcmBytes == Original.PcmBytes);

    // 垃圾字节显式拒绝
    std::vector<std::byte> const Garbage = {std::byte{1}, std::byte{2}, std::byte{3}};
    CHECK(!AudioData::deserialize(Garbage).has_value());
    // 未知格式取值拒绝
    std::vector<std::byte> const Empty = {};
    CHECK(!AudioData::deserialize(Empty).has_value());
}

// ---- 翻译器 ----

TEST_CASE(WavTranslatorHandlesSniffing)
{
    AudioFixture Fixture;
    WavTranslator Translator;

    // 扩展名认领(大小写不敏感)
    CHECK(Translator.handles(infra::Url::parse("sound.wav"), {}));
    CHECK(Translator.handles(infra::Url::parse("SOUND.WAV"), {}));
    // 魔数认领(扩展名无关)
    std::vector<std::byte> Head;
    pushFourCC(Head, "RIFF");
    pushU32LE(Head, 36);
    pushFourCC(Head, "WAVE");
    CHECK(Translator.handles(infra::Url::parse("audio.bin"), Head));
    // 非 wav 且无魔数 → 不认领
    CHECK(!Translator.handles(infra::Url::parse("sound.ogg"), {}));
    CHECK(!Translator.handles(infra::Url::parse("sound"), {}));

    // 注册表查询路径(集成注册后)
    ITranslator* Found = Fixture.Translators.findFor(infra::Url::parse("sfx.wav"), {});
    REQUIRE(Found != nullptr);
    CHECK_EQ(Found->getTranslatorId(), std::string_view{"wav.audio"});
    CHECK_EQ(Found->version(), 1u);
    CHECK(Fixture.Translators.findFor(infra::Url::parse("bgm.ogg"), {}) == nullptr);
}

TEST_CASE(WavTranslatorProducesAudioAsset)
{
    AudioFixture Fixture;
    AudioData const Original = makeSine440();
    std::expected<std::vector<std::byte>, std::string> Built = buildWav(Original);
    REQUIRE(Built.has_value());

    ITranslator* Translator = Fixture.Translators.findFor(infra::Url::parse("tone.wav"), *Built);
    REQUIRE(Translator != nullptr);
    std::expected<Asset, ImportError> Result =
        Translator->translate(infra::Url::parse("tone.wav"), *Built, Fixture.context());
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->type(), EAssetType::Audio);

    AudioData const* Data = Result->as<AudioData>();
    REQUIRE(Data != nullptr);
    CHECK_EQ(Data->Format, EAudioFormat::WavPcm16);
    CHECK_EQ(Data->SampleRate, 44100u);
    CHECK_EQ(Data->Channels, 1u);
    CHECK_EQ(Data->frameCount(), SineFrames);
    CHECK(Data->PcmBytes == Original.PcmBytes);

    // 与 parseWav 直接输出一致
    std::expected<AudioData, std::string> Direct = parseWav(*Built);
    REQUIRE(Direct.has_value());
    CHECK(Data->PcmBytes == Direct->PcmBytes);
    CHECK(!Fixture.Diagnostics.empty());
}

TEST_CASE(WavTranslatorCorruptWavFails)
{
    AudioFixture Fixture;
    std::vector<std::byte> const Garbage = {std::byte{7}, std::byte{7}, std::byte{7}};
    ITranslator* Translator = Fixture.Translators.findFor(infra::Url::parse("bad.wav"), Garbage);
    REQUIRE(Translator != nullptr);
    std::expected<Asset, ImportError> Result =
        Translator->translate(infra::Url::parse("bad.wav"), Garbage, Fixture.context());
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::TranslateFailed);
    CHECK_EQ(Result.error().Stage, EImportStage::Translate);
}

TEST_CASE(WavTranslatorSourceLimitEnforced)
{
    AudioFixture Fixture;
    Fixture.Limits.MaxSourceBytes = 16;   // 任意有效 WAV 都会超限
    std::expected<std::vector<std::byte>, std::string> Built = buildWav(makeSine440());
    REQUIRE(Built.has_value());
    ITranslator* Translator = Fixture.Translators.findFor(infra::Url::parse("tone.wav"), *Built);
    REQUIRE(Translator != nullptr);
    std::expected<Asset, ImportError> Result =
        Translator->translate(infra::Url::parse("tone.wav"), *Built, Fixture.context());
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::LimitExceeded);
}

// ---- codec 直载 ----

TEST_CASE(AudioCodecRoundtripViaAsset)
{
    AudioFixture Fixture;   // 注册 EAssetType::Audio codec
    AudioData const Original = makeSine440();
    std::expected<std::vector<std::byte>, std::string> Blob = Original.serialize();
    REQUIRE(Blob.has_value());

    Asset AssetValue =
        Asset::fromBytes(infra::Url::parse("clip.audio"), EAssetType::Audio, *Blob);
    AudioData const* Data = AssetValue.as<AudioData>();
    REQUIRE(Data != nullptr);
    CHECK_EQ(Data->Format, Original.Format);
    CHECK_EQ(Data->SampleRate, Original.SampleRate);
    CHECK_EQ(Data->Channels, Original.Channels);
    CHECK(Data->PcmBytes == Original.PcmBytes);

    // 编码方向: 经注册表 codec 由 Any 重新编码
    IAssetCodec* Codec = AssetCodecRegistry::instance().find(EAssetType::Audio);
    REQUIRE(Codec != nullptr);
    std::expected<std::vector<std::byte>, std::string> Encoded = Codec->encode(infra::Any{*Data});
    REQUIRE(Encoded.has_value());
    std::expected<AudioData, std::string> Restored = AudioData::deserialize(*Encoded);
    REQUIRE(Restored.has_value());
    CHECK(Restored->PcmBytes == Original.PcmBytes);
}

TEST_CASE(AudioCodecRejectsGarbagePayload)
{
    AudioFixture Fixture;
    std::vector<std::byte> const Garbage = {std::byte{1}, std::byte{2}, std::byte{3}};
    Asset AssetValue =
        Asset::fromBytes(infra::Url::parse("bad.audio"), EAssetType::Audio, Garbage);
    CHECK(AssetValue.as<AudioData>() == nullptr);
    CHECK(AssetValue.state() == EAssetState::Failed);
    CHECK(!AssetValue.error().empty());
}
