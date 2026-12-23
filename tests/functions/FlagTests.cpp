// ============================================================================
// FlagTests.cpp — infra::Flags 测试(EXCLUDE_FROM_ALL, 开关 PICTOR_BUILD_TESTS=ON):
// 编译期约束 / 构造 / 位运算 / 复合赋值 / 比较 / hasAny-hasAll 语义 /
// count-any-none / set-clear / forEachSet 遍历 / 裸枚举混用重载 / constexpr 求值.
// ============================================================================

#include "TestHarness.hpp"

#include <infra/functions/Flag.hpp>

#include <cstdint>
#include <type_traits>

namespace
{
// ---- 测试枚举 ----
// 组合掩码按惯例声明为具名枚举值(参照 LogDestination_t 的 Console/All 写法),
// 因为裸枚举之间刻意不提供 | 运算符.

enum class ETestFlag : uint8_t {
    None = 0,
    A    = 1 << 0,
    B    = 1 << 1,
    C    = 1 << 2,
    D    = 1 << 3,
    AB   = (1 << 0) | (1 << 1),
    AC   = (1 << 0) | (1 << 2),
    Top  = 1 << 7,   // 最高位: 验证整型提升下的截断与 popcnt/tzcnt 边界
};

using TestFlags = infra::Flags<ETestFlag>;

enum class ETestFlag32 : uint32_t {
    None  = 0,
    Bit0  = 1u << 0,
    Bit16 = 1u << 16,
    Bit31 = 1u << 31,
    High  = (1u << 16) | (1u << 31),
};

using TestFlags32 = infra::Flags<ETestFlag32>;

// ---- 负向约束样本(编译期拒绝, 见下方 static_assert) ----

enum class ETestSigned : int32_t { Negative = -1 };

struct NotAnEnum {};

// ---- 编译期事实 ----

static_assert(infra::EnumFlag<ETestFlag>);
static_assert(infra::EnumFlag<ETestFlag32>);
static_assert(!infra::EnumFlag<ETestSigned>);
static_assert(!infra::EnumFlag<int32_t>);
static_assert(!infra::EnumFlag<NotAnEnum>);

static_assert(sizeof(TestFlags) == sizeof(uint8_t));
static_assert(sizeof(TestFlags32) == sizeof(uint32_t));
static_assert(std::is_trivially_copyable_v<TestFlags>);
static_assert(std::is_nothrow_default_constructible_v<TestFlags>);

// ---- constexpr 求值: 全部查询/组合/遍历可在编译期完成 ----

static_assert(TestFlags(ETestFlag::A).Value == 1);
static_assert(TestFlags(static_cast<uint8_t>(0x05)).Value == 0x05);
static_assert((TestFlags(ETestFlag::A) | TestFlags(ETestFlag::B)).Value == 0x03);
static_assert((TestFlags(ETestFlag::A) | ETestFlag::B).Value == 0x03);
static_assert((ETestFlag::A | TestFlags(ETestFlag::B)).Value == 0x03);
static_assert((ETestFlag::A & (TestFlags(ETestFlag::A) | TestFlags(ETestFlag::B))).Value == 0x01);
static_assert((ETestFlag::A ^ TestFlags(ETestFlag::A)).Value == 0x00);
static_assert((~TestFlags(ETestFlag::A)).Value == 0xFE);
static_assert(TestFlags(ETestFlag::A).hasAny(ETestFlag::A));
static_assert(!TestFlags(ETestFlag::A).hasAny(ETestFlag::B));
static_assert((TestFlags(ETestFlag::A) | ETestFlag::B).hasAll(ETestFlag::A));
static_assert(!TestFlags(ETestFlag::A).hasAll(ETestFlag::AB));
static_assert(TestFlags(ETestFlag::None).hasAll(ETestFlag::None));
static_assert((TestFlags(ETestFlag::A) | ETestFlag::Top).count() == 2);
static_assert(TestFlags(ETestFlag::Top).count() == 1);
static_assert(TestFlags32(ETestFlag32::Bit31).count() == 1);
static_assert(TestFlags(ETestFlag::A).any() && !TestFlags(ETestFlag::None).any());
static_assert(TestFlags(ETestFlag::None).none() && !TestFlags(ETestFlag::A).none());
static_assert(static_cast<bool>(TestFlags(ETestFlag::A)) == true);
static_assert(static_cast<bool>(TestFlags(ETestFlag::None)) == false);

constexpr uint32_t sumOfSetBits(TestFlags Flags) noexcept
{
    uint32_t Sum = 0;
    Flags.forEachSet([&Sum](ETestFlag E) { Sum += static_cast<uint32_t>(E); });
    return Sum;
}

static_assert(sumOfSetBits(TestFlags(ETestFlag::A) | ETestFlag::Top) == 1 + 128);
static_assert(sumOfSetBits(TestFlags(ETestFlag::None)) == 0);

constexpr TestFlags makeCombined() noexcept
{
    TestFlags Result;
    Result |= ETestFlag::A;
    Result |= TestFlags(ETestFlag::B);
    Result.set(ETestFlag::D, true);
    Result.set(ETestFlag::C, false);   // 未置位时 clear 为 no-op
    return Result;
}

static_assert(makeCombined().Value == 0x0B);   // A | B | D

static_assert(noexcept(TestFlags().set(ETestFlag::A)));
static_assert(noexcept(TestFlags().clear(ETestFlag::A)));
static_assert(noexcept(TestFlags().hasAny(ETestFlag::A)));
static_assert(noexcept(TestFlags().count()));

} // namespace

TEST_CASE(ConstructorAndValueSemantics)
{
    TestFlags Empty;
    CHECK_EQ(Empty.Value, 0);
    CHECK(Empty.none());

    TestFlags const FromEnum(ETestFlag::A);
    CHECK_EQ(FromEnum.Value, 1);

    TestFlags const FromMask(static_cast<uint8_t>(0x82));
    CHECK_EQ(FromMask.Value, 0x82);

    // 平凡值语义: 拷贝/赋值与底层整型一致.
    TestFlags Copy = FromEnum;
    CHECK(Copy == FromEnum);
    CHECK(Copy == ETestFlag::A);
    CHECK(Copy != ETestFlag::B);
    CHECK(Copy != TestFlags(ETestFlag::B));
}

TEST_CASE(BitwiseOperators)
{
    TestFlags const Ab = TestFlags(ETestFlag::A) | ETestFlag::B;
    CHECK_EQ(Ab.Value, 0x03);
    CHECK_EQ((TestFlags(ETestFlag::A) | TestFlags(ETestFlag::D)).Value, 0x09);
    CHECK_EQ((TestFlags(ETestFlag::A) ^ Ab).Value, 0x02);
    CHECK_EQ((Ab & TestFlags(ETestFlag::B)).Value, 0x02);

    // 与裸枚举混用(右侧成员重载).
    CHECK_EQ((TestFlags(ETestFlag::A) | ETestFlag::B).Value, 0x03);
    CHECK_EQ((Ab & ETestFlag::B).Value, 0x02);
    CHECK_EQ((TestFlags(ETestFlag::A) ^ ETestFlag::A).Value, 0x00);

    // 取反仅作用于位宽内(uint8: 0x01 -> 0xFE).
    CHECK_EQ((~TestFlags(ETestFlag::A)).Value, 0xFE);
    CHECK((~TestFlags(ETestFlag::A)).hasAny(ETestFlag::B));
    CHECK((~TestFlags(ETestFlag::A)).hasAll(ETestFlag::Top));
}

TEST_CASE(CompoundAssignment)
{
    TestFlags Value;
    Value |= ETestFlag::A;
    CHECK_EQ(Value.Value, 0x01);
    Value |= TestFlags(ETestFlag::B);
    CHECK_EQ(Value.Value, 0x03);
    Value &= ETestFlag::B;
    CHECK_EQ(Value.Value, 0x02);
    Value ^= TestFlags(ETestFlag::B) | ETestFlag::Top;
    CHECK_EQ(Value.Value, 0x80);
    Value &= ~TestFlags(ETestFlag::Top);
    CHECK_EQ(Value.Value, 0x00);
}

TEST_CASE(HasAnyHasAll)
{
    TestFlags const Mask(ETestFlag::AB);

    CHECK(Mask.hasAny(ETestFlag::A));
    CHECK(Mask.hasAny(ETestFlag::B));
    CHECK(!Mask.hasAny(ETestFlag::C));
    CHECK(!Mask.hasAny(ETestFlag::Top));

    CHECK(Mask.hasAll(ETestFlag::A));
    CHECK(Mask.hasAll(ETestFlag::AB));
    CHECK(!Mask.hasAll(ETestFlag::AC));
    CHECK(Mask.hasAll(ETestFlag::None));   // 空掩码恒真

    // 32 位宽度: 高位不受整型提升影响.
    TestFlags32 const Wide = TestFlags32(ETestFlag32::Bit16) | ETestFlag32::Bit31;
    CHECK(Wide.hasAny(ETestFlag32::Bit31));
    CHECK(Wide.hasAll(ETestFlag32::High));
    CHECK(!Wide.hasAny(ETestFlag32::Bit0));
}

TEST_CASE(CountAnyNone)
{
    CHECK_EQ(TestFlags(static_cast<uint8_t>(0x0B)).count(), 3u);   // A | B | D
    CHECK_EQ(TestFlags(ETestFlag::Top).count(), 1u);
    CHECK_EQ(TestFlags(static_cast<uint8_t>(0xFF)).count(), 8u);
    CHECK_EQ(TestFlags(ETestFlag::None).count(), 0u);

    TestFlags32 WideCount;
    WideCount.set(ETestFlag32::Bit0);
    WideCount.set(ETestFlag32::High);
    CHECK_EQ(WideCount.count(), 3u);
    CHECK_EQ(TestFlags32(static_cast<uint32_t>(0xFFFFFFFFu)).count(), 32u);

    TestFlags const Empty;
    TestFlags const Filled(ETestFlag::A);
    CHECK(Empty.none() && !Empty.any());
    CHECK(Filled.any() && !Filled.none());
}

TEST_CASE(SetClear)
{
    TestFlags Value;
    Value.set(ETestFlag::A);
    CHECK_EQ(Value.Value, 0x01);
    Value.set(ETestFlag::AB);
    CHECK_EQ(Value.Value, 0x03);
    Value.set(ETestFlag::Top, true);
    CHECK_EQ(Value.Value, 0x83);

    Value.clear(ETestFlag::B);
    CHECK_EQ(Value.Value, 0x81);   // 只清 B, 其它保留
    Value.clear(ETestFlag::Top);
    CHECK_EQ(Value.Value, 0x01);
    Value.clear(ETestFlag::A);
    CHECK_EQ(Value.Value, 0x00);

    // 双参 set: 条件置位/清位.
    Value.set(ETestFlag::A, true);
    Value.set(ETestFlag::B, false);
    CHECK_EQ(Value.Value, 0x01);
    Value.set(ETestFlag::A, false);
    CHECK_EQ(Value.Value, 0x00);
}

TEST_CASE(ForEachSet)
{
    TestFlags const Value = TestFlags(ETestFlag::A) | ETestFlag::C | ETestFlag::Top;

    uint32_t VisitCount = 0;
    uint8_t  VisitMask  = 0;
    Value.forEachSet([&](ETestFlag E) {
        ++VisitCount;
        VisitMask |= static_cast<uint8_t>(E);
    });
    CHECK_EQ(VisitCount, 3u);
    CHECK_EQ(VisitMask, 0x85);          // A | C | Top
    CHECK_EQ(VisitCount, Value.count());

    // 空位集: 零次回调.
    uint32_t EmptyVisits = 0;
    TestFlags(ETestFlag::None).forEachSet([&](ETestFlag) { ++EmptyVisits; });
    CHECK_EQ(EmptyVisits, 0u);

    // 单高位: 恰好一次.
    uint32_t TopVisits = 0;
    TestFlags(ETestFlag::Top).forEachSet([&](ETestFlag E) {
        ++TopVisits;
        CHECK(E == ETestFlag::Top);
    });
    CHECK_EQ(TopVisits, 1u);
}

TEST_CASE(FreeMixedOverloads)
{
    // 枚举 | Flags / 枚举 & Flags / 枚举 ^ Flags(左操作数为裸枚举).
    TestFlags const Right = TestFlags(ETestFlag::B) | ETestFlag::Top;
    CHECK_EQ((ETestFlag::A | Right).Value, 0x83);
    CHECK_EQ((ETestFlag::A & Right).Value, 0x00);
    CHECK_EQ((ETestFlag::A ^ Right).Value, 0x83);

    // 链式组合: 首次 E|F 得 Flags, 后续走成员重载.
    TestFlags const Chained = ETestFlag::A | TestFlags(ETestFlag::B) | ETestFlag::D;
    CHECK_EQ(Chained.Value, 0x0B);
    CHECK_EQ(Chained.count(), 3u);
}

TEST_CASE(WideUnderlyingType)
{
    TestFlags32 const Wide = TestFlags32(ETestFlag32::Bit0) | ETestFlag32::Bit16 | ETestFlag32::Bit31;
    CHECK_EQ(Wide.count(), 3u);
    CHECK_EQ((~TestFlags32(ETestFlag32::Bit31)).Value, 0x7FFFFFFFu);
    CHECK_EQ((ETestFlag32::Bit16 | TestFlags32(ETestFlag32::Bit0)).Value, 0x00010001u);
}
