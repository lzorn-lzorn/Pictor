// Tests for pictor::infra::string split family —— <infra/string/String.hpp> 的通用
// Delimiter 契约切分: SplitOptions(KeepEmpty/MaxSplit/FromRight) + 三层输出形态
// (split 物化 / splitInto 直写 / splitView 惰性) + 适配器
// byChar / bySubstring / byAnyOf(字符集合) / byWhitespace(空白类) / byPredicate(码点谓词),
// 语义对齐 Python str.split / str.rsplit。
//
// 覆盖: 空源、尾随空段、连续分隔符折叠、MaxSplit 余量并入末段、UTF-8 多字节码点
// (码点级匹配, 非码元级)、char16_t 变体、空分隔符抛异常。

#include "TestFramework.h"

#include <infra/string/String.hpp>

#include <initializer_list>
#include <iterator>
#include <vector>

using namespace pictor::infra;
using namespace pictor::infra::string;
using namespace pictor::infra::literals;

namespace
{
    bool matches(const std::vector<U8StringView> &Parts,
                 std::initializer_list<U8StringView> Expected)
    {
        if (Parts.size() != Expected.size())
        {
            return false;
        }
        size_t Index = 0;
        for (const U8StringView Piece : Expected)
        {
            if (Parts[Index] != Piece)
            {
                return false;
            }
            ++Index;
        }
        return true;
    }
} // namespace

PICTOR_TEST_CASE(SplitSingleChar)
{
    PICTOR_CHECK(matches(split("a,b,c"_sv, ','), {"a"_sv, "b"_sv, "c"_sv}));
    PICTOR_CHECK(matches(split("a,,b,"_sv, ','), {"a"_sv, ""_sv, "b"_sv, ""_sv}));
    PICTOR_CHECK(matches(split("abc"_sv, ','), {"abc"_sv}));
    // 空源: Python "".split(",") == [""]
    PICTOR_CHECK(matches(split(""_sv, ','), {""_sv}));
}

PICTOR_TEST_CASE(SplitSubstring)
{
    PICTOR_CHECK(matches(split("a::b::c"_sv, "::"_sv), {"a"_sv, "b"_sv, "c"_sv}));
    PICTOR_CHECK(matches(split("a::b"_sv, "::"_sv), {"a"_sv, "b"_sv}));
    // 裸视图 = 子串语义(非字符集合): ",;" 未连续出现 → 不切
    PICTOR_CHECK(matches(split("a;b,c"_sv, ",;"_sv), {"a;b,c"_sv}));
}

PICTOR_TEST_CASE(SplitCharSet)
{
    // 变参形态(字符内联存储, 自含)
    PICTOR_CHECK(matches(split("a,b;c"_sv, byAnyOf(',', ';')), {"a"_sv, "b"_sv, "c"_sv}));
    // 视图形态(不拥有 Chars)
    PICTOR_CHECK(matches(split("a,b;c"_sv, byAnyOf(",;"_sv)), {"a"_sv, "b"_sv, "c"_sv}));
    // C 串形态
    PICTOR_CHECK(matches(split("a,b;c"_sv, byAnyOf(",;")), {"a"_sv, "b"_sv, "c"_sv}));
    // 单元素集合
    PICTOR_CHECK(matches(split("a,b"_sv, byAnyOf(',')), {"a"_sv, "b"_sv}));
    // 集合含不在源中的字符
    PICTOR_CHECK(matches(split("a,b"_sv, byAnyOf(',', '|')), {"a"_sv, "b"_sv}));
}

PICTOR_TEST_CASE(SplitWhitespaceSemantics)
{
    // 空白连续段折叠 + 前导/尾随吸收, 空段永不产生
    PICTOR_CHECK(matches(splitWhitespace("  a  b "_sv), {"a"_sv, "b"_sv}));
    PICTOR_CHECK(matches(splitWhitespace("   "_sv), {}));
    PICTOR_CHECK(splitWhitespace(""_sv).empty());
    // MaxSplit 用尽后剩余原文(含内部空白)整体并入末段
    PICTOR_CHECK(matches(splitWhitespace("a b c"_sv, 1), {"a"_sv, "b c"_sv}));
    // NBSP U+00A0(0xC2 0xA0)属 Unicode 空白, 码点级判定
    PICTOR_CHECK(matches(splitWhitespace("a\xC2\xA0" "b"_sv), {"a"_sv, "b"_sv}));
}

PICTOR_TEST_CASE(SplitMaxSplit)
{
    PICTOR_CHECK(matches(split("a,b,c"_sv, ',', true, 1), {"a"_sv, "b,c"_sv}));
    // MaxSplit=0: 一次也不切, 原文整段(Python maxsplit=0 语义)
    PICTOR_CHECK(matches(split("a,b,c"_sv, ',', true, 0), {"a,b,c"_sv}));
    PICTOR_CHECK(matches(split("a,b,c"_sv, ',', true, 5), {"a"_sv, "b"_sv, "c"_sv}));
}

PICTOR_TEST_CASE(SplitKeepEmptyFalse)
{
    PICTOR_CHECK(matches(split("a,,b"_sv, ',', false), {"a"_sv, "b"_sv}));
    PICTOR_CHECK(split(",,,"_sv, ',', false).empty());
    PICTOR_CHECK(matches(split(",, "_sv, ',', false), {" "_sv}));
    // 通用形态等价
    PICTOR_CHECK(matches(split("a,,b"_sv, byChar(','), SplitOptions{false, -1, false}),
                         {"a"_sv, "b"_sv}));
}

PICTOR_TEST_CASE(RSplitFromRight)
{
    PICTOR_CHECK(matches(rsplit("a.b.c"_sv, '.', true, 1), {"a.b"_sv, "c"_sv}));
    PICTOR_CHECK(matches(rsplit("a.b.c"_sv, '.'), {"a"_sv, "b"_sv, "c"_sv}));
    PICTOR_CHECK(matches(rsplit("a::b::c"_sv, "::"_sv, true, 1), {"a::b"_sv, "c"_sv}));
    // 通用形态等价(FromRight + MaxSplit)
    PICTOR_CHECK(matches(split("a.b.c"_sv, byChar('.'), SplitOptions{true, 1, true}),
                         {"a.b"_sv, "c"_sv}));
    // 尾随空段从右切
    PICTOR_CHECK(matches(rsplit("a,"_sv, ',', true, 1), {"a"_sv, ""_sv}));
}

PICTOR_TEST_CASE(SplitByPredicate)
{
    PICTOR_CHECK(matches(split("a1b22c"_sv,
                               byPredicate([](char32_t Cp) { return Cp >= '0' && Cp <= '9'; }),
                               SplitOptions{false, -1, false}),
                         {"a"_sv, "b"_sv, "c"_sv}));
    // 谓词 + FromRight
    PICTOR_CHECK(matches(split("a1b2c"_sv,
                               byPredicate([](char32_t Cp) { return Cp >= '0' && Cp <= '9'; }),
                               SplitOptions{false, 1, true}),
                         {"a1b"_sv, "c"_sv}));
}

PICTOR_TEST_CASE(SplitUtf8CodePointDelimiters)
{
    // '·' U+00B7 = 0xC2 0xB7(2 字节); '…' U+2026 = 0xE2 0x80 0xA6(3 字节)。
    // 码点级匹配: 分隔符按整码点命中并按码点宽度推进, 不会切成半个字符。
    PICTOR_CHECK(matches(split("a\xC2\xB7" "b"_sv, byAnyOf("\xC2\xB7"_sv)), {"a"_sv, "b"_sv}));
    PICTOR_CHECK(matches(split("x\xE2\x80\xA6y"_sv, byAnyOf("\xE2\x80\xA6"_sv)),
                         {"x"_sv, "y"_sv}));
    // FromRight + MaxSplit: 最后一个 3 字节分隔符命中
    PICTOR_CHECK(matches(split("x\xE2\x80\xA6y\xE2\x80\xA6z"_sv,
                               byAnyOf("\xE2\x80\xA6"_sv), SplitOptions{true, 1, true}),
                         {"x\xE2\x80\xA6y"_sv, "z"_sv}));
}

PICTOR_TEST_CASE(SplitIntoDirectWrite)
{
    std::vector<U8StringView> Parts;
    splitInto("a,b;c"_sv, byAnyOf(',', ';'), std::back_inserter(Parts));
    PICTOR_CHECK(matches(Parts, {"a"_sv, "b"_sv, "c"_sv}));

    // 返回推进后的输出迭代器, 可继续写入
    std::vector<U8StringView> More;
    auto Out = splitInto("a,b"_sv, ","_sv, std::back_inserter(More), false);
    PICTOR_CHECK(matches(More, {"a"_sv, "b"_sv}));
    *Out++ = "c"_sv;
    PICTOR_CHECK(matches(More, {"a"_sv, "b"_sv, "c"_sv}));
}

PICTOR_TEST_CASE(SplitViewLazy)
{
    std::vector<U8StringView> Parts;
    for (const U8StringView Segment : splitView("a,,b,"_sv, ','))
    {
        Parts.push_back(Segment);
    }
    PICTOR_CHECK(matches(Parts, {"a"_sv, ""_sv, "b"_sv, ""_sv}));

    // 空源保留空段
    Parts.clear();
    for (const U8StringView Segment : splitView(""_sv, ','))
    {
        Parts.push_back(Segment);
    }
    PICTOR_CHECK(matches(Parts, {""_sv}));

    // KeepEmpty=false 时空源产生空范围
    Parts.clear();
    for (const U8StringView Segment : splitView(""_sv, ',', false))
    {
        Parts.push_back(Segment);
    }
    PICTOR_CHECK(Parts.empty());

    // 惰性 + FromRight(内部缓冲形态)
    Parts.clear();
    for (const U8StringView Segment : splitView("a.b.c"_sv, byChar('.'), SplitOptions{true, 1, true}))
    {
        Parts.push_back(Segment);
    }
    PICTOR_CHECK(matches(Parts, {"a.b"_sv, "c"_sv}));

    // 惰性 + MaxSplit
    Parts.clear();
    for (const U8StringView Segment : splitView("a,b,c"_sv, ',', true, 1))
    {
        Parts.push_back(Segment);
    }
    PICTOR_CHECK(matches(Parts, {"a"_sv, "b,c"_sv}));
}

PICTOR_TEST_CASE(SplitChar16)
{
    const std::vector<U16StringView> Parts = split(U16StringView(u"a,b;c"), byAnyOf(u',', u';'));
    PICTOR_CHECK_EQ(Parts.size(), 3u);
    PICTOR_CHECK(Parts[0] == U16StringView(u"a"));
    PICTOR_CHECK(Parts[1] == U16StringView(u"b"));
    PICTOR_CHECK(Parts[2] == U16StringView(u"c"));

    const std::vector<U16StringView> WhitespaceParts = splitWhitespace(U16StringView(u" a  b "));
    PICTOR_CHECK_EQ(WhitespaceParts.size(), 2u);
    PICTOR_CHECK(WhitespaceParts[0] == U16StringView(u"a"));
    PICTOR_CHECK(WhitespaceParts[1] == U16StringView(u"b"));
}

PICTOR_TEST_CASE(SplitEmptySeparatorThrows)
{
    PICTOR_CHECK_THROWS(split("a"_sv, ""_sv), std::invalid_argument);
    PICTOR_CHECK_THROWS((void)bySubstring(""_sv), std::invalid_argument);
}
