// HashTests.cpp — 哈希算法已知答案(golden)回归测试。
//
// xxHash64 被 Tag 用作唯一持久化 id、属存档格式的一部分(永久冻结), 本套件用
// 官方公开测试向量 + 项目自生成向量双重锁定, 任何算法改动都会在此失败。
// 官方向量来源: xxHash 规范 (https://github.com/Cyan4973/xxHash), 与 FNV-1a
// 的公开参考值 (https://en.wikipedia.org/wiki/Fowler–Noll–Vo_hash_function)。

#include "TestFramework.h"

#include <infra/math/Hash.hpp>

#include <bit>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace infra;

namespace
{
    // 官方 xxHash64 参考向量(seed = 0), 与任何符合规范的实现逐位一致
    struct XxhCase
    {
        std::string_view Input;
        uint64_t Expected;
    };
    constexpr XxhCase XxhGoldenCases[] = {
        {"", 0xEF46DB3751D8E999ULL},
        {"a", 0xD24EC4F1A98C6E5BULL},
        {"abc", 0x44BC2CF5AD770999ULL},
        // 项目自生成冻结向量(由本实现生成后锁定; Tag 存档 id 的回归锁):
        {"Pictor", 0x9CFD02A7B5D61817ULL},
        {"Entity", 0x986F3BCADBD866FBULL},
        {"Transform", 0xEC773DF7CE54D3E5ULL},
        {"MeshRenderer", 0xD3F4F2935AF2F6F1ULL},
        {"main_camera", 0x52567C1BA0BB3648ULL},
    };

    // FNV-1a 64 公开参考值
    struct FnvCase
    {
        std::string_view Input;
        uint64_t Expected;
    };
    constexpr FnvCase FnvGoldenCases[] = {
        {"", 0xCBF29CE484222325ULL},
        {"a", 0xAF63DC4C8601EC8CULL},
        {"foobar", 0x85944171F73967E8ULL},
    };
}

PICTOR_TEST_CASE(Hash_XxHash64OfficialVectors)
{
    for (XxhCase const& Case : XxhGoldenCases) {
        uint64_t const HashValue = hash::xxHash64(
            reinterpret_cast<uint8_t const*>(Case.Input.data()), Case.Input.size());
        PICTOR_CHECK_EQ(HashValue, Case.Expected);
    }
}

PICTOR_TEST_CASE(Hash_XxHash64StringViewMatchesBytes)
{
    // 视图路径与原始字节路径必须一致(char 与宽字符经小端分解)
    for (XxhCase const& Case : XxhGoldenCases) {
        uint64_t const ViaBytes = hash::xxHash64(
            reinterpret_cast<uint8_t const*>(Case.Input.data()), Case.Input.size());
        uint64_t const ViaView = hash::xxHash64(StringView(Case.Input));
        PICTOR_CHECK_EQ(ViaBytes, ViaView);
    }
    // 长输入(触发 32 字节主循环)
    std::string const Long = "The quick brown fox jumps over the lazy dog. 0123456789";
    uint64_t const ViaBytes = hash::xxHash64(reinterpret_cast<uint8_t const*>(Long.data()), Long.size());
    uint64_t const ViaView = hash::xxHash64(StringView(Long));
    PICTOR_CHECK_EQ(ViaBytes, ViaView);
    // 种子: 非零种子一致
    uint64_t const SeededA = hash::xxHash64(reinterpret_cast<uint8_t const*>(Long.data()), Long.size(), 42u);
    uint64_t const SeededB = hash::xxHash64(StringView(Long), 42u);
    PICTOR_CHECK_EQ(SeededA, SeededB);
}

PICTOR_TEST_CASE(Hash_XxHash64ConstexprAgreesWithRuntime)
{
    // 常量求值与运行时求值必须逐位一致(Tag 的 constexpr 冻结 id 依赖此性质)
    constexpr uint64_t ConstexprHash = hash::xxHash64(StringView("Pictor"));
    uint64_t const RuntimeHash = hash::xxHash64(StringView("Pictor"));
    PICTOR_CHECK_EQ(ConstexprHash, RuntimeHash);
}

PICTOR_TEST_CASE(Hash_Fnv1a64ReferenceVectors)
{
    for (FnvCase const& Case : FnvGoldenCases) {
        uint64_t const HashValue = hash::fnv1a64(
            reinterpret_cast<uint8_t const*>(Case.Input.data()), Case.Input.size());
        PICTOR_CHECK_EQ(HashValue, Case.Expected);
        PICTOR_CHECK_EQ(hash::fnv1a64(StringView(Case.Input)), Case.Expected);
    }
}

PICTOR_TEST_CASE(Hash_FoldCaseAscii)
{
    // 大小写折叠: 与 equalsCaseInsensitive 语义配对
    std::string const Upper = "HELLO-WORLD";
    std::string const Lower = "hello-world";
    std::string const Mixed = "Hello-World";
    PICTOR_CHECK_EQ(hash::foldCaseAscii(StringView(Upper)), hash::foldCaseAscii(StringView(Lower)));
    PICTOR_CHECK_EQ(hash::foldCaseAscii(StringView(Mixed)), hash::foldCaseAscii(StringView(Lower)));
    PICTOR_CHECK_NE(hash::fnv1a64(StringView(Upper)), hash::fnv1a64(StringView(Lower)));
}

PICTOR_TEST_CASE(Hash_MixHashDistribution)
{
    // 终结器对连续小整数(弱哈希的典型输入)在 2 的幂桶数下必须充分扩散
    constexpr size_t BucketCount = 1024;
    std::vector<size_t> Counts(BucketCount, 0);
    for (size_t Value = 0; Value < 100000; ++Value) {
        ++Counts[hash::mixHash(Value) & (BucketCount - 1)];
    }
    size_t MaxCount = 0;
    for (size_t Count : Counts) {
        MaxCount = (std::max)(MaxCount, Count);
    }
    // 10 万个连续值: 每桶期望 ~98; 最大桶超过 200 视为扩散失败
    PICTOR_CHECK_LT(MaxCount, 200u);
}

PICTOR_TEST_CASE(Hash_TransparentHashInterop)
{
    // 透明哈希支持工程内字符串与 std 字符串族
    hash::TransparentHash const Hasher;
    std::string_view const StdView("hello");
    std::string const StdString("hello");
    PICTOR_CHECK_EQ(Hasher(StdView), Hasher(StdString));
    PICTOR_CHECK_EQ(Hasher(StdString), Hasher(StringView("hello")));

    // 异构查找: String 键 + string_view 查询, 零临时构造
    std::unordered_map<std::string, int, hash::TransparentHash, std::equal_to<>> Map;
    Map.emplace("key", 42);
    PICTOR_CHECK(Map.contains(std::string_view("key")));
    PICTOR_CHECK(!Map.contains(std::string_view("other")));
}

PICTOR_TEST_CASE(Hash_VectorAndMatrixHashing)
{
    std::unordered_set<Vec3i> Set;
    Set.insert(Vec3i(1, 2, 3));
    PICTOR_CHECK(Set.contains(Vec3i(1, 2, 3)));
    PICTOR_CHECK(!Set.contains(Vec3i(3, 2, 1)));

    std::unordered_map<Vec2f, int> FloatMap;
    FloatMap[Vec2f(0.0f, 1.0f)] = 1;
    PICTOR_CHECK(FloatMap.contains(Vec2f(-0.0f, 1.0f))); // ±0 同键

    // NaN: 哈希规范化(NaN == NaN 恒 false, 无序容器按 == 语义自然找不到;
    // 但哈希必须对不同 NaN 位模式一致, 满足 Hash 要求)
    PICTOR_CHECK_EQ(hash::hashVector(Vec2f(NaN, 1.0f)), hash::hashVector(Vec2f(NaN, 1.0f)));
    PICTOR_CHECK_EQ(hash::hashVector(Vec2f(std::bit_cast<float>(0x7FC01234u), 0.0f)),
                    hash::hashVector(Vec2f(std::bit_cast<float>(0x7FC05678u), 0.0f)));

    std::unordered_map<Mat2f, int> MatrixMap;
    MatrixMap[Mat2f::identity()] = 1;
    PICTOR_CHECK(MatrixMap.contains(Mat2f::identity()));
}

PICTOR_TEST_CASE(Hash_TagFreezeContract)
{
    // Tag 的冻结 id 哈希: 用固定字符串锁定(与 XxhGoldenCases 中的 "Pictor" 一致)
    constexpr uint64_t Frozen = hash::xxHash64(StringView("Pictor"));
    PICTOR_CHECK_EQ(Frozen, 0x9CFD02A7B5D61817ULL);
}

// 常量求值回归
static_assert(hash::xxHash64(StringView("abc")) == 0x44BC2CF5AD770999ULL);
static_assert(hash::fnv1a64(StringView("a")) == 0xAF63DC4C8601EC8CULL);
static_assert(hash::mixHash(0) == hash::mixHash(0));
static_assert(hash::hashVector(Vec2i(1, 2)) == hash::hashVector(Vec2i(1, 2)));
