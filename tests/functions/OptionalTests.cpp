// Tests for infra::Optional —— C++23 std::optional 的 C++11 语法完整实现
// (<infra/functions/Optional.hpp>), 以及 <infra/common/VersionCompatibility.hpp>
// 中的兼容层别名(compat::Optional / nullopt / make_optional 等)。
//
// 用例直接针对 infra::Optional 编写: 即使本测试以 C++23 编译, 该类型也始终是
// 独立实现(compat::Optional 在 C++23 下才别名到 std::optional), 因此这里覆盖
// 的是自有实现的全部 API 与语义。

#include "TestFramework.h"

#include "infra/common/VersionCompatibility.hpp"
#include "infra/functions/Optional.hpp"

#include <map>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
    // 统计构造/析构次数的探针类型(验证值语义: 拷贝/移动/析构的次数与时机)
    struct Probe
    {
        static int LiveCount;

        int Value = 0;

        explicit Probe(int V = 0) : Value(V) { ++LiveCount; }
        Probe(const Probe& Other) : Value(Other.Value) { ++LiveCount; }
        Probe(Probe&& Other) noexcept : Value(Other.Value) { ++LiveCount; }
        ~Probe() { --LiveCount; }

        Probe& operator=(const Probe& Other)
        {
            Value = Other.Value;
            return *this;
        }
        Probe& operator=(Probe&& Other) noexcept
        {
            Value = Other.Value;
            return *this;
        }
    };

    int Probe::LiveCount = 0;

    struct MoveOnly
    {
        int Value = 0;

        explicit MoveOnly(int V = 0) : Value(V) {}
        MoveOnly(const MoveOnly&) = delete;
        MoveOnly& operator=(const MoveOnly&) = delete;
        MoveOnly(MoveOnly&& Other) noexcept : Value(Other.Value) { Other.Value = -1; }
        MoveOnly& operator=(MoveOnly&& Other) noexcept
        {
            Value       = Other.Value;
            Other.Value = -1;
            return *this;
        }
    };

} // namespace

PICTOR_TEST_CASE(OptionalConstruction)
{
    // 默认 / nullopt / 值构造
    infra::Optional<int> A;
    PICTOR_CHECK(!A.has_value());
    PICTOR_CHECK(!A);

    infra::Optional<int> B(infra::nullopt);
    PICTOR_CHECK(!B);

    infra::Optional<int> C(42);
    PICTOR_CHECK_EQ(C.value(), 42);
    PICTOR_CHECK_EQ(*C, 42);

    const int Raw = 7;
    infra::Optional<int> D(Raw);
    PICTOR_CHECK_EQ(D.value(), 7);

    infra::Optional<std::string> E("hello"); // const char* -> std::string
    PICTOR_CHECK_EQ(*E, std::string("hello"));

    // 隐式转换(值 -> Optional)
    infra::Optional<std::string> F = std::string("world");
    PICTOR_CHECK_EQ(*F, std::string("world"));

    // in_place / in_place + initializer_list
    infra::Optional<std::pair<int, int> > G(infra::in_place, 1, 2);
    PICTOR_CHECK_EQ(G->first, 1);
    PICTOR_CHECK_EQ(G->second, 2);

    infra::Optional<std::vector<int> > H(infra::in_place, {1, 2, 3});
    PICTOR_CHECK_EQ(H->size(), 3u);
    PICTOR_CHECK_EQ((*H)[2], 3);

    // 花括号初始化列表直接推导(等价于标准的 U 默认实参)
    infra::Optional<std::vector<int> > I({4, 5, 6});
    PICTOR_CHECK_EQ(I->size(), 3u);

    // 转换构造(Optional<int> -> Optional<long>)
    infra::Optional<int> J(10);
    infra::Optional<long> K(J);
    PICTOR_CHECK_EQ(K.value(), 10L);

    infra::Optional<long> L(std::move(J));
    PICTOR_CHECK_EQ(L.value(), 10L);

    // 值语义: 拷贝后互不影响
    infra::Optional<int> M(1);
    infra::Optional<int> N(M);
    N = 2;
    PICTOR_CHECK_EQ(M.value(), 1);
    PICTOR_CHECK_EQ(N.value(), 2);
}

PICTOR_TEST_CASE(OptionalMoveSemantics)
{
    Probe::LiveCount = 0;

    {
        infra::Optional<Probe> A(infra::in_place, 5);
        PICTOR_CHECK_EQ(Probe::LiveCount, 1);

        // 移动构造: 源保持已置值(标准语义: 不重置源)
        infra::Optional<Probe> B(std::move(A));
        PICTOR_CHECK_EQ(Probe::LiveCount, 2);
        PICTOR_CHECK(A.has_value());
        PICTOR_CHECK_EQ(A->Value, 5); // Probe 移动不破坏源值

        infra::Optional<Probe> C;
        C = std::move(B);
        PICTOR_CHECK(B.has_value());
        PICTOR_CHECK_EQ(C->Value, 5);
    }
    PICTOR_CHECK_EQ(Probe::LiveCount, 0);

    // MoveOnly: 仅移动类型可用
    static_assert(std::is_move_constructible<infra::Optional<MoveOnly> >::value,
                  "Optional<MoveOnly> 应可移动构造");
    infra::Optional<MoveOnly> M(infra::in_place, 9);
    infra::Optional<MoveOnly> N(std::move(M));
    PICTOR_CHECK_EQ(N->Value, 9);
}

PICTOR_TEST_CASE(OptionalTrivialDestructorTrait)
{
    // 析构平凡性跟随 T(与 libstdc++ / libc++ 一致)
    PICTOR_CHECK(std::is_trivially_destructible<infra::Optional<int> >::value);
    PICTOR_CHECK(!std::is_trivially_destructible<infra::Optional<std::string> >::value);
}

PICTOR_TEST_CASE(OptionalAssignment)
{
    infra::Optional<int> A;

    // 值赋值(空 -> 置值)
    A = 1;
    PICTOR_CHECK_EQ(A.value(), 1);

    // 值赋值(置值 -> 置值)
    A = 2;
    PICTOR_CHECK_EQ(A.value(), 2);

    // nullopt 赋值(置空)
    A = infra::nullopt;
    PICTOR_CHECK(!A);

    // 拷贝/移动赋值
    infra::Optional<int> B(3);
    A = B;
    PICTOR_CHECK_EQ(A.value(), 3);
    A = std::move(B);
    PICTOR_CHECK_EQ(A.value(), 3);

    // 转换赋值(Optional<long> -> Optional<int>)
    infra::Optional<long> C(7L);
    A = C;
    PICTOR_CHECK_EQ(A.value(), 7);

    // 空源赋值清空目标
    infra::Optional<int> D;
    A = D;
    PICTOR_CHECK(!A);
    A = std::move(D);
    PICTOR_CHECK(!A);
}

PICTOR_TEST_CASE(OptionalObservers)
{
    const infra::Optional<int> Empty;
    const infra::Optional<int> Engaged(5);

    PICTOR_CHECK(!Empty.has_value());
    PICTOR_CHECK(Engaged.has_value());
    PICTOR_CHECK(!static_cast<bool>(Empty));
    PICTOR_CHECK(static_cast<bool>(Engaged));

    // operator* / operator->(const 与非 const)
    infra::Optional<std::pair<int, int> > P(infra::in_place, 1, 2);
    PICTOR_CHECK_EQ(P->first, 1);
    PICTOR_CHECK_EQ((*P).second, 2);
    PICTOR_CHECK_EQ(*Engaged, 5);

    // value(): 置值返回引用; 空值抛 bad_optional_access
    PICTOR_CHECK_EQ(Engaged.value(), 5);
    PICTOR_CHECK_THROWS(Empty.value(), infra::bad_optional_access);
    PICTOR_CHECK_THROWS(infra::Optional<int>().value(), infra::bad_optional_access);

    // bad_optional_access 派生自 std::exception, what() 非空
    try
    {
        (void)Empty.value();
        PICTOR_CHECK(false);
    }
    catch (const std::exception& E)
    {
        PICTOR_CHECK(E.what() != nullptr);
    }

    // value_or
    PICTOR_CHECK_EQ(Engaged.value_or(99), 5);
    PICTOR_CHECK_EQ(Empty.value_or(99), 99);
    PICTOR_CHECK_EQ(infra::Optional<std::string>().value_or("dflt"), std::string("dflt"));
}

PICTOR_TEST_CASE(OptionalEmplaceAndReset)
{
    infra::Optional<std::pair<int, int> > P;
    P.emplace(3, 4);
    PICTOR_CHECK_EQ(P->first, 3);
    PICTOR_CHECK_EQ(P->second, 4);

    // 置值时 emplace 先析构旧值
    P.emplace(5, 6);
    PICTOR_CHECK_EQ(P->second, 6);

    P.reset();
    PICTOR_CHECK(!P.has_value());
    P.reset(); // 对空对象重复 reset 安全
    PICTOR_CHECK(!P.has_value());
}

PICTOR_TEST_CASE(OptionalSwap)
{
    infra::Optional<int> A(1);
    infra::Optional<int> B(2);
    A.swap(B);
    PICTOR_CHECK_EQ(A.value(), 2);
    PICTOR_CHECK_EQ(B.value(), 1);

    infra::Optional<int> C;
    B.swap(C);
    PICTOR_CHECK(!B.has_value());
    PICTOR_CHECK_EQ(C.value(), 1);

    // 自由函数 swap(ADL)
    swap(A, C);
    PICTOR_CHECK_EQ(A.value(), 1);
    PICTOR_CHECK_EQ(C.value(), 2);

    // 双空 swap
    infra::Optional<int> D;
    infra::Optional<int> E;
    D.swap(E);
    PICTOR_CHECK(!D && !E);
}

PICTOR_TEST_CASE(OptionalComparisons)
{
    const infra::Optional<int> Empty;
    const infra::Optional<int> A(1);
    const infra::Optional<int> B(2);

    // optional vs optional
    PICTOR_CHECK(Empty == Empty);
    PICTOR_CHECK(A == A);
    PICTOR_CHECK(A != B);
    PICTOR_CHECK(Empty != A);
    PICTOR_CHECK(A < B);
    PICTOR_CHECK(B > A);
    PICTOR_CHECK(A <= B);
    PICTOR_CHECK(A <= A);
    PICTOR_CHECK(B >= A);
    PICTOR_CHECK(A >= A);
    PICTOR_CHECK(Empty < A);   // 空 < 置值
    PICTOR_CHECK(!(A < Empty));
    PICTOR_CHECK(A > Empty);   // 置值 > 空
    PICTOR_CHECK(Empty <= A);
    PICTOR_CHECK(!(A <= Empty));
    PICTOR_CHECK(A >= Empty);
    PICTOR_CHECK(Empty >= Empty);

    // optional vs nullopt(双向)
    PICTOR_CHECK(Empty == infra::nullopt);
    PICTOR_CHECK(infra::nullopt == Empty);
    PICTOR_CHECK(A != infra::nullopt);
    PICTOR_CHECK(infra::nullopt != A);
    PICTOR_CHECK(infra::nullopt < A);
    PICTOR_CHECK(!(A < infra::nullopt));
    PICTOR_CHECK(A > infra::nullopt);
    PICTOR_CHECK(!(infra::nullopt > A));
    PICTOR_CHECK(infra::nullopt <= A);
    PICTOR_CHECK(!(A <= infra::nullopt));
    PICTOR_CHECK(A >= infra::nullopt);
    PICTOR_CHECK(infra::nullopt >= Empty);

    // optional vs T(双向)
    PICTOR_CHECK(A == 1);
    PICTOR_CHECK(1 == A);
    PICTOR_CHECK(A != 3);
    PICTOR_CHECK(3 != A);
    PICTOR_CHECK(A < 2);
    PICTOR_CHECK(0 < A);
    PICTOR_CHECK(A > 0);
    PICTOR_CHECK(3 > A);
    PICTOR_CHECK(A <= 1);
    PICTOR_CHECK(1 <= A);
    PICTOR_CHECK(A >= 1);
    PICTOR_CHECK(1 >= A);
    PICTOR_CHECK(!(Empty == 0));
    PICTOR_CHECK(Empty < 0);
    PICTOR_CHECK(!(0 < Empty));

    // 异构比较(Optional<int> vs Optional<long>)
    infra::Optional<long> L(1L);
    PICTOR_CHECK(A == L);
    PICTOR_CHECK(A < infra::Optional<long>(2L));
}

PICTOR_TEST_CASE(OptionalMakeOptional)
{
    // make_optional(T&&)(decay)
    infra::Optional<int> A = infra::make_optional(5);
    PICTOR_CHECK_EQ(A.value(), 5);

    const char* Text = "abc";
    infra::Optional<std::string> B = infra::make_optional(Text);
    PICTOR_CHECK_EQ(*B, std::string("abc"));

    // make_optional<T>(args...)
    infra::Optional<std::pair<int, int> > C =
        infra::make_optional<std::pair<int, int> >(1, 2);
    PICTOR_CHECK_EQ(C->first, 1);

    // make_optional<T>(il, args...)
    infra::Optional<std::vector<int> > D =
        infra::make_optional<std::vector<int> >({1, 2, 3});
    PICTOR_CHECK_EQ(D->size(), 3u);
}

PICTOR_TEST_CASE(OptionalMonadicTransform)
{
    auto PlusOne = [](int V) { return V + 1; };

    infra::Optional<int> A(41);
    infra::Optional<int> B = A.transform(PlusOne);
    PICTOR_CHECK_EQ(B.value(), 42);

    // const& 重载
    const infra::Optional<int> CA(41);
    infra::Optional<int> CB = CA.transform(PlusOne);
    PICTOR_CHECK_EQ(CB.value(), 42);

    // && 重载(移动值进入 lambda)
    infra::Optional<std::string> S(std::string("abc"));
    infra::Optional<std::size_t> Len =
        std::move(S).transform([](std::string&& V) { return V.size(); });
    PICTOR_CHECK_EQ(Len.value(), 3u);

    // 空值: transform 不调用 f, 结果为空
    infra::Optional<int> Empty;
    infra::Optional<int> R = Empty.transform([](int V) {
        PICTOR_CHECK(false);
        return V;
    });
    PICTOR_CHECK(!R);

    // 返回类型变化(int -> std::string)
    infra::Optional<std::string> Str =
        infra::Optional<int>(7).transform([](int V) { return std::to_string(V); });
    PICTOR_CHECK_EQ(*Str, std::string("7"));
}

PICTOR_TEST_CASE(OptionalMonadicAndThenOrElse)
{
    // and_then: 链式短路
    auto Parse = [](const std::string& S) -> infra::Optional<int> {
        if (S == "n/a")
            return infra::nullopt;
        return infra::Optional<int>(static_cast<int>(S.size()));
    };

    infra::Optional<std::string> Good(std::string("abc"));
    infra::Optional<int> A = Good.and_then(Parse);
    PICTOR_CHECK_EQ(A.value(), 3);

    infra::Optional<std::string> Bad(std::string("n/a"));
    infra::Optional<int> B = Bad.and_then(Parse);
    PICTOR_CHECK(!B);

    infra::Optional<std::string> Empty;
    infra::Optional<int> C = Empty.and_then([](const std::string&) {
        PICTOR_CHECK(false);
        return infra::Optional<int>(0);
    });
    PICTOR_CHECK(!C);

    // && 重载
    infra::Optional<std::string> Moved(std::string("xy"));
    infra::Optional<int> D = std::move(Moved).and_then(
        [](std::string&& S) { return infra::Optional<int>(static_cast<int>(S.size())); });
    PICTOR_CHECK_EQ(D.value(), 2);

    // or_else: 空值走回退, 置值原样返回
    auto Fallback = []() -> infra::Optional<int> { return infra::Optional<int>(100); };

    infra::Optional<int> Filled(1);
    PICTOR_CHECK_EQ(Filled.or_else(Fallback).value(), 1);
    PICTOR_CHECK_EQ(infra::Optional<int>().or_else(Fallback).value(), 100);

    // const& 与 && 重载
    const infra::Optional<int> CFilled(2);
    PICTOR_CHECK_EQ(CFilled.or_else(Fallback).value(), 2);
    PICTOR_CHECK_EQ(infra::Optional<int>().or_else(Fallback).value(), 100);
}

PICTOR_TEST_CASE(OptionalHash)
{
    infra::Optional<int> A(42);
    infra::Optional<int> B(42);
    infra::Optional<int> C(0);
    infra::Optional<int> Empty;

    PICTOR_CHECK_EQ(std::hash<infra::Optional<int> >()(A),
                    std::hash<infra::Optional<int> >()(B));
    PICTOR_CHECK_EQ(std::hash<infra::Optional<int> >()(Empty),
                    std::hash<infra::Optional<int> >()(infra::nullopt));
    PICTOR_CHECK_NE(std::hash<infra::Optional<int> >()(A),
                    std::hash<infra::Optional<int> >()(C));

    // 与容器配合
    std::map<infra::Optional<int>, int> M;
    M[A] = 1;
    PICTOR_CHECK_EQ(M.count(A), 1u);
    PICTOR_CHECK_EQ(M.count(B), 1u);
}

PICTOR_TEST_CASE(OptionalCompatLayer)
{
    // 兼容层: compat::Optional / nullopt / nullopt_t / make_optional / in_place
    infra::compat::Optional<int> A = infra::compat::make_optional<int>(3);
    PICTOR_CHECK(A.has_value());
    PICTOR_CHECK_EQ(A.value(), 3);

    A = infra::compat::nullopt;
    PICTOR_CHECK(!A);

    infra::compat::Optional<std::pair<int, int> > P(infra::compat::in_place, 1, 2);
    PICTOR_CHECK_EQ(P->second, 2);

    // C++23 下 compat::Optional 即 std::optional(本测试构建为 C++23)
    static_assert(std::is_same<infra::compat::Optional<int>, std::optional<int> >::value,
                  "C++23 下 compat::Optional 应为 std::optional");
    static_assert(std::is_same<infra::compat::nullopt_t, std::nullopt_t>::value,
                  "C++23 下 compat::nullopt_t 应为 std::nullopt_t");

    // 兼容层 nullopt 与 std::nullopt 互通
    std::optional<int> Std = infra::compat::nullopt;
    PICTOR_CHECK(!Std);

    // 兼容层 Optional 具备 C++23 单子操作
    infra::compat::Optional<int> M(40);
    infra::compat::Optional<int> N = M.transform([](int V) { return V + 2; });
    PICTOR_CHECK_EQ(N.value(), 42);
}

PICTOR_TEST_CASE(OptionalDeductionGuide)
{
    // C++17 起支持推导指引(与 std::optional 一致)
    infra::Optional Guide(7); // 推导为 Optional<int>
    PICTOR_CHECK_EQ(Guide.value(), 7);

    infra::Optional StringGuide(std::string("abc"));
    PICTOR_CHECK_EQ(*StringGuide, std::string("abc"));
}
