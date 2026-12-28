// FlatHashTableTests.cpp — FlatHashTable 行为契约测试(无第三方框架, headless):
//
// 覆盖:
//   * 基础增删查: insert/emplace/tryEmplace/find/contains/at/operator[]/count/
//     equal_range/erase(键/迭代器/区间)/clear/迭代;
//   * 零临时 emplace/insert: 键值移动计数(emplace 与 pair<Key,T>&& 只移动一次);
//   * 异构查找: TransparentHash + std::equal_to<> 下以 string_view/const char*
//     直接查询, 零临时 key;
//   * 随机模型对拍 std::unordered_map;
//   * 迭代中删除 / 区间删除;
//   * 异常注入: 拷贝可抛类型下 erase 的强保证(表与删除前完全一致);
//   * 惰性分配 / rehash 收缩 / moved-from 空表语义;
//   * 负载因子不变式 / 局部桶迭代 / 拷贝移动交换语义.

#include "TestHarness.hpp"

#include <infra/containers/FlatHashTable.hpp>
#include <infra/math/Hash.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

// ---------------------------------------------------------------- 计数类型
// 用于断言 emplace/insert 的临时构造次数: 修复前 emplace 产生 2 个临时 pair
// 且键被拷贝 2 次; 修复后键/值各移动一次进槽。

struct CountingKey {
    static inline int Copies = 0;
    static inline int Moves  = 0;
    int Value;

    explicit CountingKey(int v = 0) : Value(v) {}
    CountingKey(const CountingKey &o) : Value(o.Value) { ++Copies; }
    CountingKey(CountingKey &&o) noexcept : Value(o.Value) { ++Moves; }
    bool operator==(const CountingKey &) const = default;
};

struct CountingKeyHash {
    size_t operator()(const CountingKey &k) const noexcept {
        return static_cast<size_t>(k.Value);
    }
};

struct CountingValue {
    static inline int Copies = 0;
    static inline int Moves  = 0;
    int Value;

    explicit CountingValue(int v = 0) : Value(v) {}
    CountingValue(const CountingValue &o) : Value(o.Value) { ++Copies; }
    CountingValue(CountingValue &&o) noexcept : Value(o.Value) { ++Moves; }
    bool operator==(const CountingValue &) const = default;
};

// ---------------------------------------------------------------- 异常注入
// 拷贝可抛 + 移动非 noexcept: 移位删除走"慢路径"(move_if_noexcept 选拷贝),
// 用于验证 erase 异常恢复的强保证。

struct FragileValue {
    static inline int RemainingThrows = 0; // >0: 第 N 次拷贝时抛
    static inline int CopyCount       = 0;
    int Value = 0;

    FragileValue() = default;
    explicit FragileValue(int v) : Value(v) {}
    FragileValue(const FragileValue &o) : Value(o.Value) {
        ++CopyCount;
        if (RemainingThrows > 0 && --RemainingThrows == 0) {
            throw std::runtime_error("injected copy failure");
        }
    }
    FragileValue(FragileValue &&o) : Value(o.Value) {} // 非 noexcept: 移位走拷贝
    bool operator==(const FragileValue &) const = default;
};

} // namespace

// ---------------------------------------------------------------- 基础操作

TEST_CASE(FlatHashBasicInsertFindErase)
{
    infra::FlatHashTable<int, int> M;
    CHECK(M.empty());
    CHECK_EQ(M.size(), 0u);

    for (int k = 0; k < 100; ++k) {
        const auto [It, Ok] = M.emplace(k, k * 2);
        CHECK(Ok);
        CHECK_EQ(It->first, k);
    }
    CHECK_EQ(M.size(), 100u);
    CHECK(!M.empty());

    for (int k = 0; k < 100; ++k) {
        CHECK(M.contains(k));
        CHECK_EQ(M.at(k), k * 2);
        const auto It = M.find(k);
        REQUIRE(It != M.end());
        CHECK_EQ(It->second, k * 2);
        // 重复插入不覆盖.
        const auto [Dup, Ok2] = M.emplace(k, -1);
        CHECK(!Ok2);
        CHECK_EQ(Dup->second, k * 2);
    }
    CHECK_EQ(M.count(42), 1u);
    CHECK_EQ(M.count(1000), 0u);

    // operator[]
    M[200] = 7;
    CHECK_EQ(M.at(200), 7);
    M[200] = 8;
    CHECK_EQ(M.at(200), 8);

    // 迭代与 const 访问.
    const auto &CM = M;
    size_t N = 0;
    for (auto It = CM.cbegin(); It != CM.cend(); ++It) {
        CHECK_EQ(It->second, It->first == 200 ? 8 : It->first * 2);
        ++N;
    }
    CHECK_EQ(N, CM.size());

    // erase(key)
    CHECK_EQ(M.erase(10), 1u);
    CHECK_EQ(M.erase(10), 0u);
    CHECK(!M.contains(10));
    CHECK_EQ(M.size(), 100u);

    // erase(iterator)
    auto It = M.find(20);
    REQUIRE(It != M.end());
    M.erase(It);
    CHECK(!M.contains(20));
    CHECK_EQ(M.size(), 99u);

    // at 缺键抛出.
    bool Threw = false;
    try {
        (void)M.at(9999);
    } catch (const std::out_of_range &) {
        Threw = true;
    }
    CHECK(Threw);

    // clear 保留容量.
    const auto BucketsBefore = M.getBucketCount();
    M.clear();
    CHECK(M.empty());
    CHECK_EQ(M.size(), 0u);
    CHECK_EQ(M.getBucketCount(), BucketsBefore);
}

// ---------------------------------------------------------------- 零临时构造

TEST_CASE(FlatHashZeroTemporaryEmplaceAndInsert)
{
    using Map = infra::FlatHashTable<CountingKey, CountingValue, CountingKeyHash,
                                     std::equal_to<CountingKey>>;
    {
        Map M;
        CountingKey::Copies = CountingKey::Moves = 0;
        CountingValue::Copies = CountingValue::Moves = 0;
        M.emplace(CountingKey(1), CountingValue(5));
        CHECK_EQ(CountingKey::Moves, 1);    // 键移动一次进槽, 零临时 pair
        CHECK_EQ(CountingKey::Copies, 0);
        CHECK_EQ(CountingValue::Moves, 1);  // 值移动一次进槽
        CHECK_EQ(CountingValue::Copies, 0);
        CHECK_EQ(M.at(CountingKey(1)).Value, 5);
    }
    {
        Map M;
        std::pair<CountingKey, CountingValue> P(CountingKey(2), CountingValue(7));
        CountingKey::Copies = CountingKey::Moves = 0;
        CountingValue::Copies = CountingValue::Moves = 0;
        M.insert(std::move(P));             // pair<Key,T>&&: 键与值都移动
        CHECK_EQ(CountingKey::Moves, 1);
        CHECK_EQ(CountingKey::Copies, 0);
        CHECK_EQ(CountingValue::Moves, 1);
        CHECK_EQ(CountingValue::Copies, 0);
    }
    {
        Map M;
        const std::pair<CountingKey, CountingValue> P(CountingKey(3), CountingValue(9));
        CountingKey::Copies = CountingKey::Moves = 0;
        CountingValue::Copies = CountingValue::Moves = 0;
        M.insert(P);                        // 左值 pair: 键与值都拷贝
        CHECK_EQ(CountingKey::Moves, 0);
        CHECK_EQ(CountingKey::Copies, 1);
        CHECK_EQ(CountingValue::Moves, 0);
        CHECK_EQ(CountingValue::Copies, 1);
    }
    {
        Map M;
        CountingKey::Copies = CountingKey::Moves = 0;
        CountingValue::Copies = CountingValue::Moves = 0;
        M.tryEmplace(CountingKey(4), CountingValue(11));
        CHECK_EQ(CountingKey::Moves, 1);
        CHECK_EQ(CountingValue::Moves, 1);
        CHECK_EQ(CountingValue::Copies, 0);
    }
}

// ---------------------------------------------------------------- 异构查找

TEST_CASE(FlatHashHeterogeneousLookup)
{
    using Map = infra::FlatHashTable<std::string, int, infra::hash::TransparentHash,
                                     std::equal_to<>>;
    Map M;
    M.emplace(std::string("alpha"), 1);
    M.emplace(std::string("beta"), 2);
    M.emplace(std::string("gamma"), 3);

    const std::string_view Alpha("alpha");
    CHECK(M.find(Alpha) != M.end());
    CHECK_EQ(M.find(Alpha)->second, 1);
    CHECK(M.find("beta") != M.end());          // const char*
    CHECK(M.find("missing") == M.end());
    CHECK(M.contains(std::string_view("gamma")));
    CHECK(!M.contains("missing"));
    CHECK_EQ(M.count(std::string_view("alpha")), 1u);
    CHECK_EQ(M.count("missing"), 0u);
    CHECK_EQ(M.at(std::string_view("beta")), 2);
    CHECK_EQ(M.getBucket(std::string_view("beta")), M.getBucket(std::string("beta")));
    CHECK_EQ(M.erase(std::string_view("gamma")), 1u);
    CHECK_EQ(M.erase("gamma"), 0u);
    CHECK_EQ(M.size(), 2u);

    auto Res = M.insertOrAssign(std::string_view("alpha"), 10);
    CHECK(!Res.second);
    CHECK_EQ(Res.first->second, 10);
    const auto Res2 = M.insertOrAssign("delta", 4);
    CHECK(Res2.second);
    CHECK_EQ(M.at("delta"), 4);

    const auto [Lo, Hi] = M.equal_range(std::string_view("alpha"));
    CHECK(Lo != M.end());
    CHECK_EQ(Lo->second, 10);
    CHECK_EQ(std::distance(Lo, Hi), 1);
    const auto Miss = M.equal_range("missing");
    CHECK(Miss.first == Miss.second);

    // const 容器异构查询.
    const Map &CM = M;
    CHECK(CM.find(std::string_view("alpha")) != CM.end());
    CHECK(CM.contains("beta"));
    CHECK_EQ(CM.at(std::string_view("beta")), 2);
    CHECK_EQ(CM.count("alpha"), 1u);
    const auto CRange = CM.equal_range(std::string_view("beta"));
    CHECK_EQ(std::distance(CRange.first, CRange.second), 1);
    CHECK_EQ(CM.getBucket("beta"), CM.getBucket(std::string("beta")));

    // 缺键 at 抛 out_of_range.
    bool Threw = false;
    try {
        (void)M.at("missing");
    } catch (const std::out_of_range &) {
        Threw = true;
    }
    CHECK(Threw);
}

// ---------------------------------------------------------------- 随机模型对拍

TEST_CASE(FlatHashModelAgainstStd)
{
    infra::FlatHashTable<int, int> M;
    std::unordered_map<int, int> Ref;
    std::mt19937 Rng(12345);
    for (int Op = 0; Op < 5000; ++Op) {
        const int Key  = static_cast<int>(Rng() % 300);
        const int Kind = static_cast<int>(Rng() % 5);
        if (Kind == 0) { // emplace
            const int Val  = static_cast<int>(Rng());
            const auto A   = M.emplace(Key, Val);
            const auto B   = Ref.emplace(Key, Val);
            CHECK(A.second == B.second);
        } else if (Kind == 1) { // erase
            CHECK(M.erase(Key) == Ref.erase(Key));
        } else if (Kind == 2) { // contains
            CHECK(M.contains(Key) == (Ref.find(Key) != Ref.end()));
        } else if (Kind == 3) { // at
            if (M.contains(Key)) {
                CHECK_EQ(M.at(Key), Ref.at(Key));
            }
        } else { // operator[]
            M[Key]  = static_cast<int>(Rng());
            Ref[Key] = M.at(Key);
        }
        CHECK_EQ(M.size(), Ref.size());
    }
    CHECK_EQ(M.size(), Ref.size());
    for (const auto &[k, v] : Ref) {
        CHECK(M.contains(k));
        CHECK_EQ(M.at(k), v);
    }
    for (const auto &[k, v] : M) {
        (void)v;
        CHECK(Ref.contains(k));
    }
}

// ---------------------------------------------------------------- 迭代中删除

TEST_CASE(FlatHashEraseDuringIteration)
{
    infra::FlatHashTable<int, int> M;
    for (int k = 0; k < 500; ++k) {
        M.emplace(k, k);
    }
    for (auto It = M.begin(); It != M.end();) {
        if (It->first % 2 == 0) {
            It = M.erase(It);
        } else {
            ++It;
        }
    }
    CHECK_EQ(M.size(), 250u);
    for (const auto &[k, v] : M) {
        CHECK(k % 2 == 1);
        CHECK_EQ(v, k);
    }
    // 全部删除.
    for (auto It = M.begin(); It != M.end(); It = M.erase(It)) {
    }
    CHECK(M.empty());
}

// ---------------------------------------------------------------- 区间删除

TEST_CASE(FlatHashRangeErase)
{
    infra::FlatHashTable<int, int> M;
    for (int k = 0; k < 100; ++k) {
        M.emplace(k, k);
    }
    auto First = M.begin();
    std::advance(First, 10);
    auto Last = M.begin();
    std::advance(Last, 30);
    (void)M.erase(First, Last);
    CHECK_EQ(M.size(), 80u);

    std::vector<int> Keys;
    for (const auto &[k, v] : M) {
        (void)v;
        Keys.push_back(k);
    }
    std::sort(Keys.begin(), Keys.end());
    CHECK_EQ(Keys.size(), 80u);
    CHECK(std::adjacent_find(Keys.begin(), Keys.end()) == Keys.end());
}

// ---------------------------------------------------------------- erase 异常强保证

TEST_CASE(FlatHashEraseThrowingCopyKeepsTableValid)
{
    using Map = infra::FlatHashTable<int, FragileValue>;
    Map M;
    const int N = 12;
    for (int k = 0; k < N; ++k) {
        M.emplace(k, FragileValue(k + 100));
    }
    CHECK_EQ(M.size(), static_cast<size_t>(N));

    std::vector<int> Expected;
    for (int k = 0; k < N; ++k) {
        Expected.push_back(k);
    }
    const auto sortedKeysOf = [](const Map &m) {
        std::vector<int> Out;
        for (const auto &[k, v] : m) {
            (void)v;
            Out.push_back(k);
        }
        std::sort(Out.begin(), Out.end());
        return Out;
    };

    // 逐键尝试删除: 武装后, 需要簇内移位的 erase 必然在第 3 次拷贝处抛出
    // (快照 1 / 临时 2 / 迁入 3), 且表必须与删除前完全一致(无重复键、无丢失);
    // 无需移位的 erase 正常完成。每轮结束都把被删键补回, 期望集恒为全部 12 键。
    bool SawThrow = false;
    for (int k = 0; k < N; ++k) {
        FragileValue::CopyCount       = 0;
        FragileValue::RemainingThrows = 3;
        bool Threw                    = false;
        try {
            (void)M.erase(k);
        } catch (const std::runtime_error &) {
            Threw = true;
            SawThrow = true;
        }
        if (Threw) {
            CHECK_EQ(M.size(), Expected.size());
            CHECK(sortedKeysOf(M) == Expected);
        } else {
            CHECK(!M.contains(k));
            CHECK_EQ(M.size(), Expected.size() - 1);
            M.emplace(k, FragileValue(k + 100)); // 补回, 保证每轮起点一致
            CHECK_EQ(M.size(), static_cast<size_t>(N));
        }
    }
    // 12/16 负载下必然存在簇内删除: 异常恢复路径至少执行过一轮。
    CHECK(SawThrow);
    CHECK_EQ(M.size(), static_cast<size_t>(N));
    CHECK(sortedKeysOf(M) == Expected);

    // 解除武装后全部删除成功.
    FragileValue::RemainingThrows = 0;
    for (int k = 0; k < N; ++k) {
        CHECK_EQ(M.erase(k), 1u);
    }
    CHECK(M.empty());
}

// ---------------------------------------------------------------- 惰性分配与收缩

TEST_CASE(FlatHashLazyAllocationAndShrink)
{
    infra::FlatHashTable<int, int> M;
    CHECK_EQ(M.getBucketCount(), 0u);          // 默认构造零分配
    CHECK(M.empty());
    CHECK(M.begin() == M.end());
    CHECK_EQ(M.getBucket(123), 0u);            // 空表 getBucket 安全返回 0

    M.emplace(1, 10);
    CHECK_EQ(M.getBucketCount(), 16u);         // 首次插入分配

    M.reserve(1000);
    CHECK_EQ(M.getBucketCount(), 2048u);

    for (int k = 0; k < 1000; ++k) {
        M.emplace(k, k * 2);
    }
    CHECK_EQ(M.size(), 1000u);
    M.rehash(64);                              // 元素仍在: 下限为 size/0.875+1, 保持 2048
    CHECK_EQ(M.getBucketCount(), 2048u);
    M.clear();
    M.rehash(64);                              // 空表收缩到 64
    CHECK_EQ(M.getBucketCount(), 64u);
    for (int k = 0; k < 1000; ++k) {
        CHECK(!M.contains(k));
    }
    M.rehash(0);                               // 完全释放, 回到惰性状态
    CHECK_EQ(M.getBucketCount(), 0u);
    M.emplace(5, 50);
    CHECK_EQ(M.getBucketCount(), 16u);
    CHECK_EQ(M.at(5), 50);

    // moved-from 表保持空语义.
    infra::FlatHashTable<int, int> Src;
    Src.emplace(7, 70);
    infra::FlatHashTable<int, int> Dst(std::move(Src));
    CHECK_EQ(Src.getBucketCount(), 0u);
    CHECK_EQ(Src.getBucket(7), 0u);
    CHECK_EQ(Dst.at(7), 70);
}

// ---------------------------------------------------------------- 负载因子不变式

TEST_CASE(FlatHashLoadFactorInvariant)
{
    infra::FlatHashTable<int, int> M;
    for (int k = 0; k < 500; ++k) {
        M.emplace(k, k);
        CHECK(M.getLoadFactor() <= M.getMaxLoadFactor());
    }
    M.setMaxLoadFactor(0.5f);
    CHECK_EQ(M.getMaxLoadFactor(), 0.5f);
    for (int k = 500; k < 600; ++k) {
        M.emplace(k, k);
        CHECK(M.getLoadFactor() <= M.getMaxLoadFactor());
    }
}

// ---------------------------------------------------------------- 局部桶迭代

TEST_CASE(FlatHashLocalBucketIteration)
{
    infra::FlatHashTable<int, int> M;
    for (int k = 0; k < 200; ++k) {
        M.emplace(k, k * 3);
    }
    size_t Total = 0;
    for (size_t B = 0; B < M.getBucketCount(); ++B) {
        const size_t Dist = static_cast<size_t>(std::distance(M.begin(B), M.end(B)));
        CHECK_EQ(Dist, M.getBucketSize(B));
        for (auto It = M.begin(B); It != M.end(B); ++It) {
            CHECK_EQ(M.getBucket(It->first), B);
            CHECK_EQ(It->second, It->first * 3);
        }
        Total += Dist;
    }
    CHECK_EQ(Total, M.size());
}

// ---------------------------------------------------------------- 拷贝/移动/交换

TEST_CASE(FlatHashCopyMoveSwap)
{
    infra::FlatHashTable<int, int> A;
    for (int k = 0; k < 50; ++k) {
        A.emplace(k, k * 10);
    }
    infra::FlatHashTable<int, int> B(A);       // 拷贝构造
    CHECK_EQ(B.size(), A.size());
    for (const auto &[k, v] : B) {
        CHECK_EQ(v, k * 10);
    }
    B.at(1) = 999;
    CHECK_EQ(A.at(1), 10);                     // 深拷贝

    infra::FlatHashTable<int, int> C;
    C = A;                                     // 拷贝赋值
    CHECK_EQ(C.size(), A.size());
    CHECK_EQ(C.at(2), 20);

    infra::FlatHashTable<int, int> D(std::move(A)); // 移动构造
    CHECK(A.empty());
    CHECK_EQ(A.getBucketCount(), 0u);
    CHECK_EQ(D.size(), 50u);

    infra::FlatHashTable<int, int> E;
    E = std::move(D);                          // 移动赋值
    CHECK(D.empty());
    CHECK_EQ(E.size(), 50u);

    infra::FlatHashTable<int, int> F;
    F.swap(E);
    CHECK(E.empty());
    CHECK_EQ(F.size(), 50u);
    swap(E, F);                                // ADL swap
    CHECK_EQ(E.size(), 50u);
    CHECK(F.empty());
}

// ---------------------------------------------------------------- 迭代器基础

TEST_CASE(FlatHashIteratorBasics)
{
    infra::FlatHashTable<int, int> M;
    for (int k = 0; k < 100; ++k) {
        M.emplace(k, k);
    }
    CHECK_EQ(static_cast<size_t>(std::distance(M.begin(), M.end())), M.size());
    std::vector<int> Fwd;
    std::vector<int> Rev;
    for (auto It = M.begin(); It != M.end(); ++It) {
        Fwd.push_back(It->first);
    }
    for (auto It = M.rbegin(); It != M.rend(); ++It) {
        Rev.push_back(It->first);
    }
    std::reverse(Rev.begin(), Rev.end());
    CHECK(Fwd == Rev);
}
