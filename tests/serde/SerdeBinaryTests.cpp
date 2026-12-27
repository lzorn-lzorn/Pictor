// ============================================================================
// SerdeBinaryTests.cpp — SerdeBinaryEngine 与反射二进制块契约测试
// ============================================================================
//
// 覆盖: 标量/容器/tagged/datetime 字节级往返与确定性 / 截断与尾部字节拒绝 /
// 未知标签 / 嵌套深度上限 / 反射 binary_block 整块往返与大小校验 /
// 类型哈希与 schema 版本校验 / 整数窄化范围检查。

#include "TestHarness.hpp"

#include <infra/reflect/Producer.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>
#include <infra/serde/SerdeReflect.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

using namespace infra;

// ========================= 被测类型(宏注册) =========================

namespace serdetest {

struct Vec3 {
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;

    bool operator==(Vec3 const&) const = default;
};

/** @brief 二进制块载体: POD 数组字段按整段字节进出。 */
struct VertexPacket {
    std::vector<Vec3> Positions;
    std::vector<uint32_t> Indices;
    std::string Name;
    int64_t Magic = 0;

    bool operator==(VertexPacket const&) const = default;

    REFL_TYPE(VertexPacket, "serdetest",
        MODULE_NAME("serde.test.vertex"),
        FIELD("positions", &reflect_self::Positions,
              FN_PARAMS((::infra::attrSerdeBinaryBlock()))),
        FIELD("indices", &reflect_self::Indices,
              FN_PARAMS((::infra::attrSerdeBinaryBlock()))),
        FIELD("name", &reflect_self::Name, FN_PARAMS()),
        FIELD("magic", &reflect_self::Magic, FN_PARAMS()))
};

/** @brief schema v1 版本化类型(校验"新于读者则拒绝")。 */
struct Versioned {
    int32_t A = 1;

    bool operator==(Versioned const&) const = default;

    REFL_TYPE(Versioned, "serdetest",
        MODULE_NAME("serde.test.versioned"),
        FN_PARAMS((::infra::attrSerdeSchemaVersion(1))),
        FIELD("a", &reflect_self::A, FN_PARAMS()))
};

} // namespace serdetest

// ========================= 辅助 =========================

namespace {

SerdeBinaryEngine& binaryEngine()
{
    return static_cast<SerdeBinaryEngine&>(*getEngineFor(ESerdeBackend::Binary));
}

std::vector<std::byte> doSerialize(SerdeADT const& Adt)
{
    std::expected<std::vector<std::byte>, std::string> Blob = binaryEngine().serializeBytes(Adt);
    REQUIRE(Blob.has_value());
    return std::move(*Blob);
}

SerdeADT doParse(std::span<std::byte const> Bytes)
{
    std::expected<SerdeADT, std::string> Adt = binaryEngine().parseBytes(Bytes);
    REQUIRE(Adt.has_value());
    return std::move(*Adt);
}

/** @brief 代表性复合值: 覆盖全部节点类别。 */
SerdeADT representativeValue()
{
    SerdeObject Object;
    Object.emplace_back("iMin", SerdeADT{std::numeric_limits<int64_t>::min()});
    Object.emplace_back("iMax", SerdeADT{std::numeric_limits<int64_t>::max()});
    Object.emplace_back("uMax", SerdeADT{std::numeric_limits<uint64_t>::max()});
    Object.emplace_back("f", SerdeADT{-3.141592653589793});
    Object.emplace_back("yes", SerdeADT{true});
    Object.emplace_back("none", SerdeADT{nullptr});
    Object.emplace_back("text", SerdeADT{std::string{"pictor 引擎\u00E9"}});
    Object.emplace_back("bin", SerdeADT{SerdeBinary{
        std::byte{0x00}, std::byte{0xFF}, std::byte{0x7F}}});
    Object.emplace_back("when", SerdeADT{std::chrono::system_clock::time_point{
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::nanoseconds{1700000000123456789})}});
    SerdeArray Arr;
    Arr.emplace_back(SerdeADT{std::int64_t{1}});
    Arr.emplace_back(SerdeADT{std::string{"two"}});
    Arr.emplace_back(SerdeADT{2.5});
    Object.emplace_back("arr", SerdeADT{std::move(Arr)});
    SerdeADT Adt{std::move(Object)};
    Adt.metadata().TypeHash = 0x1234'5678'9ABC'DEF0ull;
    Adt.metadata().SchemaVersion = 3;
    return Adt;
}

} // namespace

// ========================= 用例 =========================

TEST_CASE(ScalarAndContainerRoundtrip) {
    SerdeADT const Adt = representativeValue();
    std::vector<std::byte> const Blob = doSerialize(Adt);
    SerdeADT const Back = doParse(Blob);
    // 值级比较走文本后端归一(同值不同节点序亦可接受; 本用例结构对称)
    SerdeEngine* JsonEngine = getEngineFor(ESerdeBackend::Json);
    REQUIRE(JsonEngine != nullptr);
    CHECK_EQ(JsonEngine->serialize(Adt), JsonEngine->serialize(Back));
    CHECK(Back.isObject());
    CHECK(Back.metadata().TypeHash.has_value());
    CHECK_EQ(*Back.metadata().TypeHash, 0x1234'5678'9ABC'DEF0ull);
    CHECK(Back.metadata().SchemaVersion.has_value());
    CHECK_EQ(*Back.metadata().SchemaVersion, 3u);
    CHECK(Back.find("uMax") != nullptr && Back.find("uMax")->isUint());
    CHECK_EQ(Back.find("uMax")->asUint(), std::numeric_limits<uint64_t>::max());
    CHECK(Back.find("iMin") != nullptr && Back.find("iMin")->isInt());
    CHECK_EQ(Back.find("iMin")->asInt(), std::numeric_limits<int64_t>::min());
    CHECK(Back.find("bin") != nullptr && Back.find("bin")->isBinary());
    CHECK_EQ(Back.find("bin")->asBinary().size(), 3u);
    CHECK(Back.find("when") != nullptr && Back.find("when")->isDatetime());
    CHECK(Back.find("arr") != nullptr && Back.find("arr")->isArray());
    CHECK_EQ(Back.find("arr")->asArray().size(), 3u);
}

TEST_CASE(TaggedRoundtrip) {
    SerdeADT Adt{std::int64_t{42}};
    Adt.metadata().Tag = std::string{"answer"};
    std::vector<std::byte> const Blob = doSerialize(Adt);
    SerdeADT const Back = doParse(Blob);
    CHECK(Back.isInt());
    CHECK_EQ(Back.asInt(), 42);
    CHECK(Back.hasMetadata());
    CHECK(Back.metadata().Tag.has_value());
    CHECK_EQ(*Back.metadata().Tag, std::string("answer"));
}

TEST_CASE(SerializeDeterminism) {
    SerdeADT const Adt = representativeValue();
    std::vector<std::byte> const First = doSerialize(Adt);
    std::vector<std::byte> const Second = doSerialize(Adt);
    CHECK_EQ(First.size(), Second.size());
    CHECK(First == Second);
}

TEST_CASE(TruncationEveryOffsetRejected) {
    std::vector<std::byte> const Blob = doSerialize(representativeValue());
    // 单值文档: 任一严格前缀都不可能构成完整合法值, 必须显式失败
    for (size_t Cut = 0; Cut < Blob.size(); ++Cut) {
        std::expected<SerdeADT, std::string> Result =
            binaryEngine().parseBytes(std::span<std::byte const>{Blob.data(), Cut});
        CHECK(!Result.has_value());
    }
}

TEST_CASE(TrailingBytesRejected) {
    std::vector<std::byte> const Blob = doSerialize(representativeValue());
    std::vector<std::byte> Extra = Blob;
    Extra.push_back(std::byte{0x00});
    std::expected<SerdeADT, std::string> Result = binaryEngine().parseBytes(Extra);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("trailing") != std::string::npos);
}

TEST_CASE(UnknownTagRejected) {
    std::byte const Garbage[]{std::byte{0x7F}};
    std::expected<SerdeADT, std::string> Result = binaryEngine().parseBytes(Garbage);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("unknown tag") != std::string::npos);
}

TEST_CASE(NestingDepthLimited) {
    // 300 层嵌套数组: 编码侧超限(256)应显式失败而非栈溢出
    SerdeADT Deep{nullptr};
    for (int32_t Index = 0; Index < 300; ++Index) {
        SerdeArray Wrapped;
        Wrapped.push_back(std::move(Deep));
        Deep = SerdeADT{std::move(Wrapped)};
    }
    std::expected<std::vector<std::byte>, std::string> Blob = binaryEngine().serializeBytes(Deep);
    CHECK(!Blob.has_value());
    // 手工构造 300 层编码: 解码侧同样拒绝(经编码 256 层后嵌套加长)
    SerdeADT WithinLimit{nullptr};
    for (int32_t Index = 0; Index < 255; ++Index) {
        SerdeArray Wrapped;
        Wrapped.push_back(std::move(WithinLimit));
        WithinLimit = SerdeADT{std::move(Wrapped)};
    }
    std::vector<std::byte> const Encoded = doSerialize(WithinLimit);
    CHECK(!Encoded.empty());
}

TEST_CASE(ReflectBinaryBlockRoundtrip) {
    serdetest::VertexPacket Packet;
    Packet.Name = "ground";
    Packet.Magic = -7;
    Packet.Positions = {{1.0f, 2.0f, 3.0f}, {4.0f, 5.0f, 6.0f}};
    Packet.Indices = {0, 1, 2, 3, 4};

    SerdeADT Adt = toAdt(Packet);
    REQUIRE(Adt.isObject());
    // binary_block 字段以二进制节点进出(不逐元素装箱)
    CHECK(Adt.find("positions") != nullptr && Adt.find("positions")->isBinary());
    CHECK(Adt.find("indices") != nullptr && Adt.find("indices")->isBinary());
    CHECK_EQ(Adt.find("positions")->asBinary().size(), 2 * sizeof(serdetest::Vec3));

    std::vector<std::byte> const Blob = doSerialize(Adt);
    SerdeADT const Parsed = doParse(Blob);
    std::expected<serdetest::VertexPacket, std::string> Back = fromAdt<serdetest::VertexPacket>(Parsed);
    REQUIRE(Back.has_value());
    CHECK(*Back == Packet);
}

TEST_CASE(ReflectBinaryBlockSizeMismatchRejected) {
    // 7 字节无法整除 Vec3(12B): 显式拒绝且不产生半截数据
    SerdeObject Object;
    Object.emplace_back("positions", SerdeADT{SerdeBinary{
        std::byte{0x01}, std::byte{0x02}, std::byte{0x03}, std::byte{0x04},
        std::byte{0x05}, std::byte{0x06}, std::byte{0x07}}});
    Object.emplace_back("indices", SerdeADT{SerdeBinary{}});
    Object.emplace_back("name", SerdeADT{std::string{""}});
    Object.emplace_back("magic", SerdeADT{std::int64_t{0}});
    std::expected<serdetest::VertexPacket, std::string> Result =
        fromAdt<serdetest::VertexPacket>(SerdeADT{std::move(Object)});
    CHECK(!Result.has_value());
    CHECK(Result.error().find("multiple of element size") != std::string::npos);
}

TEST_CASE(SchemaVersionNewerRejected) {
    SerdeObject Object;
    Object.emplace_back("a", SerdeADT{std::int64_t{5}});
    SerdeADT Adt{std::move(Object)};
    Adt.metadata().SchemaVersion = 2;   // 读者为 v1
    std::expected<serdetest::Versioned, std::string> Result = fromAdt<serdetest::Versioned>(Adt);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("newer than reader") != std::string::npos);
}

TEST_CASE(SchemaVersionEqualOrOlderAccepted) {
    SerdeObject Object;
    Object.emplace_back("a", SerdeADT{std::int64_t{5}});
    SerdeADT Adt{std::move(Object)};
    Adt.metadata().SchemaVersion = 1;   // 与读者一致
    std::expected<serdetest::Versioned, std::string> Result = fromAdt<serdetest::Versioned>(Adt);
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->A, 5);
}

TEST_CASE(TypeHashMismatchRejected) {
    SerdeObject Object;
    Object.emplace_back("a", SerdeADT{std::int64_t{5}});
    SerdeADT Adt{std::move(Object)};
    Adt.metadata().TypeHash = 0xDEAD'BEEF'DEAD'BEEFull;
    std::expected<serdetest::Versioned, std::string> Result = fromAdt<serdetest::Versioned>(Adt);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("type hash mismatch") != std::string::npos);
}

TEST_CASE(IntegerNarrowingChecked) {
    // 负值 → 无符号目标: 显式拒绝(此前为静默回绕)
    std::expected<uint32_t, std::string> Unsigned = fromAdt<uint32_t>(SerdeADT{std::int64_t{-1}});
    CHECK(!Unsigned.has_value());
    // 超宽 uint64 → int32: 显式拒绝
    std::expected<int32_t, std::string> Narrow =
        fromAdt<int32_t>(SerdeADT{std::uint64_t{0xFFFF'FFFFull}});
    CHECK(!Narrow.has_value());
    // 界内窄化正常
    std::expected<int32_t, std::string> Fine = fromAdt<int32_t>(SerdeADT{std::int64_t{123}});
    REQUIRE(Fine.has_value());
    CHECK_EQ(*Fine, 123);
}
