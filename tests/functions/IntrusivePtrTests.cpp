// IntrusivePtrTests.cpp — infra::IntrusivePtr 测试.
//
// 覆盖:
//   * 编译期: sizeof == sizeof(T*), noexcept 属性, 转换约束, concept;
//   * 生命周期: 构造/拷贝/移动/赋值/reset/swap/detach 的引用计数,
//     含 add_ref=false 接管、reset(get())、自赋值、空指针;
//   * 比较与哈希: 与裸指针/nullptr/同类指针的 ==/!=/<=>/<, std::hash;
//   * 转换: intrusive_ptr<U> -> intrusive_ptr<T> 构造/赋值与指针转换助手;
//   * intrusive_ref_counter: 原子/非原子冒烟, 多线程并发拷贝;
//   * 可选: 与 boost::intrusive_ptr 互操作 (环境中存在 Boost 头时自动启用).
//
// 可用 sanitizer 运行: MSVC /fsanitize=address; GCC/Clang -fsanitize=address,undefined.
// 见 CMakeLists.txt 的 INTRUSIVE_PTR_SANITIZE 开关与本目录 README.

#include <infra/functions/IntrusivePtr.hpp>

#include "TestHarness.hpp"

#include <array>
#include <atomic>
#include <compare>
#include <concepts>
#include <cstdint>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

using infra::IntrusivePtr;

// ---------------------------------------------------------------------------
// 编译期属性
// ---------------------------------------------------------------------------

namespace counting
{
struct Widget;
} // namespace counting

static_assert(sizeof(IntrusivePtr<counting::Widget>) == sizeof(counting::Widget*));
static_assert(sizeof(IntrusivePtr<counting::Widget const>) == sizeof(counting::Widget const*));
static_assert(std::is_nothrow_default_constructible_v<IntrusivePtr<counting::Widget>>);
static_assert(std::is_nothrow_copy_constructible_v<IntrusivePtr<counting::Widget>>);
static_assert(std::is_nothrow_move_constructible_v<IntrusivePtr<counting::Widget>>);
static_assert(std::is_nothrow_copy_assignable_v<IntrusivePtr<counting::Widget>>);
static_assert(std::is_nothrow_move_assignable_v<IntrusivePtr<counting::Widget>>);
static_assert(std::is_nothrow_destructible_v<IntrusivePtr<counting::Widget>>);
static_assert(std::is_nothrow_swappable_v<IntrusivePtr<counting::Widget>>);
static_assert(std::same_as<IntrusivePtr<counting::Widget>::element_type, counting::Widget>);
static_assert(std::same_as<IntrusivePtr<counting::Widget>::pointer, counting::Widget*>);
static_assert(noexcept(std::declval<IntrusivePtr<counting::Widget>&>().detach()));
static_assert(noexcept(std::declval<IntrusivePtr<counting::Widget>&>().swap(
    std::declval<IntrusivePtr<counting::Widget>&>())));

// ---------------------------------------------------------------------------
// 自定义 ADL 计数器 (不继承任何基类)
// ---------------------------------------------------------------------------

namespace counting
{

struct Counters
{
    static inline std::atomic<int32_t> AddCalls{0};
    static inline std::atomic<int32_t> ReleaseCalls{0};
    static inline std::atomic<int32_t> LiveObjects{0};
    static inline std::atomic<int32_t> Destructions{0};

    static void reset() noexcept
    {
        AddCalls = 0;
        ReleaseCalls = 0;
        LiveObjects = 0;
        Destructions = 0;
    }
};

struct Widget
{
    int32_t Value = 0;
    // mutable: 允许经 const 指针 (IntrusivePtr<Widget const>) 修改计数.
    mutable std::atomic<int32_t> RefCount{0}; // 真实引用计数: 归零才允许 delete

    explicit Widget(int32_t InValue) : Value(InValue) { ++Counters::LiveObjects; }
    ~Widget()
    {
        --Counters::LiveObjects;
        ++Counters::Destructions;
    }
};

// 协议函数: 必须位于 Widget 的关联命名空间, 由 IntrusivePtr 经 ADL 调用.
inline void intrusive_ptr_add_ref(Widget* Pointer) noexcept
{
    ++Counters::AddCalls;
    ++Pointer->RefCount;
}
inline void intrusive_ptr_release(Widget* Pointer) noexcept
{
    ++Counters::ReleaseCalls;
    if (--Pointer->RefCount == 0)
        delete Pointer;
}
inline void intrusive_ptr_add_ref(Widget const* Pointer) noexcept
{
    ++Counters::AddCalls;
    ++Pointer->RefCount;
}
inline void intrusive_ptr_release(Widget const* Pointer) noexcept
{
    ++Counters::ReleaseCalls;
    if (--Pointer->RefCount == 0)
        delete Pointer;
}

} // namespace counting

static_assert(infra::IntrusiveRefCounted<counting::Widget>);
static_assert(infra::IntrusiveRefCounted<counting::Widget const>);

// constexpr: 空指针的默认构造/比较/移动/交换可在编译期完成.
// (放在 Widget 完整定义之后, 避免析构器在计数重载可见前被实例化)
constexpr IntrusivePtr<counting::Widget> ConstexprEmpty{};
static_assert(!ConstexprEmpty);
static_assert(ConstexprEmpty.get() == nullptr);
static_assert(ConstexprEmpty == nullptr);
static_assert((ConstexprEmpty <=> nullptr) == std::strong_ordering::equal);

constexpr IntrusivePtr<counting::Widget> makeConstexprNull() noexcept
{
    IntrusivePtr<counting::Widget> First{};
    IntrusivePtr<counting::Widget> Second{};
    First.swap(Second);
    IntrusivePtr<counting::Widget> Third(std::move(Second));
    return Third;
}
constexpr IntrusivePtr<counting::Widget> ConstexprMovedNull = makeConstexprNull();
static_assert(!ConstexprMovedNull);

TEST_CASE(RawPointerConstructionAndTakeover)
{
    counting::Counters::reset();
    {
        counting::Widget* const Raw = new counting::Widget(1); // Live=1
        IntrusivePtr<counting::Widget> P(Raw);                 // AddCalls=1
        CHECK_EQ(counting::Counters::AddCalls, 1);
        CHECK_EQ(counting::Counters::ReleaseCalls, 0);
        CHECK(P);
        CHECK(P.get() == Raw);
        CHECK_EQ(P->Value, 1);
        CHECK_EQ((*P).Value, 1);
        CHECK(P == Raw);
        CHECK(Raw == P);
        CHECK_EQ(counting::Counters::LiveObjects, 1);
    } // P 析构: ReleaseCalls=1, delete → Live=0
    CHECK_EQ(counting::Counters::ReleaseCalls, 1);
    CHECK_EQ(counting::Counters::LiveObjects, 0);
    CHECK_EQ(counting::Counters::Destructions, 1);

    // add_ref=false: 接管调用方持有的现有引用.
    counting::Counters::reset();
    {
        counting::Widget* const Raw = new counting::Widget(2); // Live=1
        IntrusivePtr<counting::Widget> P(Raw, true);           // AddCalls=1
        counting::Widget* const Detached = P.detach();         // 计数不变
        CHECK(!P);
        CHECK_EQ(counting::Counters::AddCalls, 1);
        CHECK_EQ(counting::Counters::ReleaseCalls, 0);
        IntrusivePtr<counting::Widget> Q(Detached, false);     // 接管: 不增计数
        CHECK(Q.get() == Raw);
        CHECK_EQ(counting::Counters::AddCalls, 1);
        CHECK_EQ(counting::Counters::ReleaseCalls, 0);
        CHECK_EQ(counting::Counters::LiveObjects, 1);
    } // Q 析构: ReleaseCalls=1, delete → Live=0
    CHECK_EQ(counting::Counters::ReleaseCalls, 1);
    CHECK_EQ(counting::Counters::LiveObjects, 0);
    CHECK_EQ(counting::Counters::Destructions, 1);

    // 空指针构造不触发任何计数调用.
    counting::Counters::reset();
    {
        IntrusivePtr<counting::Widget> P(nullptr);
        IntrusivePtr<counting::Widget> Q(nullptr, false);
        CHECK(!P);
        CHECK(!Q);
        CHECK_EQ(counting::Counters::AddCalls, 0);
        CHECK_EQ(counting::Counters::ReleaseCalls, 0);
    }
    CHECK_EQ(counting::Counters::AddCalls, 0);
    CHECK_EQ(counting::Counters::ReleaseCalls, 0);
    CHECK_EQ(counting::Counters::Destructions, 0);
}

TEST_CASE(CopyMoveAssignResetSwapCounts)
{
    counting::Counters::reset();
    {
        IntrusivePtr<counting::Widget> A(new counting::Widget(10)); // AddCalls=1, Live=1
        IntrusivePtr<counting::Widget> B(A);                        // AddCalls=2
        IntrusivePtr<counting::Widget> C(std::move(B));             // AddCalls=2, B 空
        CHECK(!B);
        CHECK(C.get() == A.get());
        CHECK(C == A);
        IntrusivePtr<counting::Widget> D;
        D = C;                                                      // AddCalls=3
        IntrusivePtr<counting::Widget> E;
        E = std::move(D);                                           // AddCalls=3, D 空
        CHECK(!D);
        CHECK(E.get() == A.get());
        E = nullptr;                                                // ReleaseCalls=1
        CHECK(!E);
        CHECK_EQ(counting::Counters::AddCalls, 3);
        CHECK_EQ(counting::Counters::ReleaseCalls, 1);

        // 自赋值 (拷贝): 先 +1 后 -1, 对象存活.
        A = A;
        CHECK(A);
        CHECK_EQ(A->Value, 10);
        CHECK_EQ(counting::Counters::AddCalls, 4);
        CHECK_EQ(counting::Counters::ReleaseCalls, 2);

        // 自移动赋值: 计数不变, 对象存活.
        A = std::move(A);
        CHECK(A);
        CHECK_EQ(A->Value, 10);
        CHECK_EQ(counting::Counters::AddCalls, 4);
        CHECK_EQ(counting::Counters::ReleaseCalls, 2);

        // reset(get()): 临时对象 +1 与旧引用相抵, 不能误释放.
        C.reset(C.get());
        CHECK(C);
        CHECK_EQ(C->Value, 10);
        CHECK_EQ(counting::Counters::AddCalls, 5);
        CHECK_EQ(counting::Counters::ReleaseCalls, 3);
        CHECK_EQ(counting::Counters::LiveObjects, 1);

        // 裸指针赋值 (默认 add_ref=true): 旧对象引用释放, 新对象 +1.
        counting::Widget* const Raw2 = new counting::Widget(20); // Live=2
        A = Raw2;                                                // AddCalls=6
        CHECK_EQ(A->Value, 20);
        CHECK_EQ(counting::Counters::AddCalls, 6);
        CHECK_EQ(counting::Counters::ReleaseCalls, 4); // 旧 widget10 (C 仍持有, 未删除)

        // reset(raw, false): 接管调用方已持有的引用 (此处为 H 经 add_ref=true
        // 获得的引用), 不增计数; 旧引用 (widget20) 释放并删除.
        counting::Widget* const Raw3 = new counting::Widget(30); // Live=3
        IntrusivePtr<counting::Widget> H(Raw3);                  // AddCalls=7, ref=1
        A.reset(H.detach(), false);                              // ReleaseCalls=5 (widget20 删除)
        CHECK(!H);
        CHECK_EQ(A->Value, 30);
        CHECK_EQ(counting::Counters::AddCalls, 7);
        CHECK_EQ(counting::Counters::ReleaseCalls, 5);
        CHECK_EQ(counting::Counters::LiveObjects, 2); // widget10 + widget30

        // 交换: 成员/自由 swap 与 std::swap 均不改变计数.
        counting::Widget* const Raw4 = new counting::Widget(40); // Live=3
        IntrusivePtr<counting::Widget> F(Raw4);                  // AddCalls=8
        infra::swap(A, F);
        CHECK_EQ(A->Value, 40);
        CHECK_EQ(F->Value, 30);
        CHECK_EQ(counting::Counters::AddCalls, 8);
        CHECK_EQ(counting::Counters::ReleaseCalls, 5);
        std::swap(A, F);
        CHECK_EQ(A->Value, 30);
        CHECK_EQ(F->Value, 40);
        CHECK_EQ(counting::Counters::AddCalls, 8);
        CHECK_EQ(counting::Counters::ReleaseCalls, 5);

        // detach + 重新接管 (detach 交出的引用已计入 widget30 的计数).
        counting::Widget* const Raw5 = A.detach();
        CHECK(!A);
        CHECK_EQ(counting::Counters::AddCalls, 8);
        CHECK_EQ(counting::Counters::ReleaseCalls, 5);
        IntrusivePtr<counting::Widget> G(Raw5, false); // 接管 widget30
        CHECK_EQ(G->Value, 30);
        G.reset();                                     // ReleaseCalls=6 (widget30 删除, Live=2)
        CHECK(!G);
        CHECK_EQ(counting::Counters::AddCalls, 8);
        CHECK_EQ(counting::Counters::ReleaseCalls, 6);
        CHECK_EQ(counting::Counters::LiveObjects, 2); // widget10 (C) + widget40 (F)
    } // C 析构 (widget10 删除) → ReleaseCalls=7; F 析构 (widget40 删除) → ReleaseCalls=8
    CHECK_EQ(counting::Counters::AddCalls, 8);
    CHECK_EQ(counting::Counters::ReleaseCalls, 8);
    CHECK_EQ(counting::Counters::LiveObjects, 0);
    CHECK_EQ(counting::Counters::Destructions, 4); // widget10/20/30/40
}

TEST_CASE(ConstPointerSupport)
{
    counting::Counters::reset();
    {
        IntrusivePtr<counting::Widget const> P(new counting::Widget(7)); // 经 const 重载 +1
        CHECK_EQ(P->Value, 7);
        IntrusivePtr<counting::Widget> M(new counting::Widget(8));
        IntrusivePtr<counting::Widget const> C(M); // +1
        IntrusivePtr<counting::Widget const> C2;
        C2 = M;                                    // +1
        CHECK_EQ(C2->Value, 8);
        C2 = C2;                                    // 自赋值安全: 临时 +1 与旧引用相抵
        CHECK_EQ(counting::Counters::AddCalls, 5);
        CHECK_EQ(counting::Counters::ReleaseCalls, 1);
        CHECK_EQ(counting::Counters::LiveObjects, 2);
    }
    CHECK_EQ(counting::Counters::ReleaseCalls, 5);
    CHECK_EQ(counting::Counters::LiveObjects, 0);
    CHECK_EQ(counting::Counters::Destructions, 2);
}

// ---------------------------------------------------------------------------
// 比较与哈希 (空实现计数: 对象不 delete, 只比较地址)
// ---------------------------------------------------------------------------

namespace ordering
{

struct Item
{
    int32_t Id = 0;
};

inline void intrusive_ptr_add_ref(Item*) noexcept {}
inline void intrusive_ptr_release(Item*) noexcept {}

} // namespace ordering

TEST_CASE(NullAndPointerComparisons)
{
    IntrusivePtr<ordering::Item> P;
    CHECK(P == nullptr);
    CHECK(nullptr == P);
    CHECK(!(P != nullptr));
    CHECK_EQ(P.get(), static_cast<ordering::Item*>(nullptr));

    std::array<ordering::Item, 2> Items{};
    IntrusivePtr<ordering::Item> A(&Items[0]);
    IntrusivePtr<ordering::Item> B(&Items[1]);
    CHECK(A != nullptr);
    CHECK(nullptr != A);
    CHECK(A == &Items[0]);
    CHECK(&Items[1] == B);
    CHECK(A != B);
    // 数组元素地址升序由布局保证: &Items[0] < &Items[1].
    CHECK(A < B);
    CHECK(B > A);
    CHECK(A <= B);
    CHECK(B >= A);
    CHECK(A <=> B == std::strong_ordering::less);
    CHECK(B <=> A == std::strong_ordering::greater);
    CHECK(A <=> A == std::strong_ordering::equal);
    CHECK(A <=> &Items[0] == std::strong_ordering::equal);
    CHECK(&Items[1] <=> A == std::strong_ordering::greater);
    CHECK(A <=> nullptr == std::strong_ordering::greater);
    CHECK(P <=> nullptr == std::strong_ordering::equal);

    // 哈希: 同一地址哈希一致 (MSVC/GCC 的 hash<T*> 即地址), 可用于无序容器.
    std::unordered_set<IntrusivePtr<ordering::Item>> Set;
    Set.insert(A);
    Set.insert(B);
    CHECK(Set.contains(A));
    CHECK(Set.contains(B));
    CHECK_EQ(Set.size(), size_t{2});
    CHECK_EQ(std::hash<IntrusivePtr<ordering::Item>>{}(A), std::hash<ordering::Item*>{}(A.get()));
}

// ---------------------------------------------------------------------------
// 派生/基类层级: 转换构造与赋值, 指针转换助手
// ---------------------------------------------------------------------------

namespace hierarchy
{

struct Counters
{
    static inline std::atomic<int32_t> AddCalls{0};
    static inline std::atomic<int32_t> ReleaseCalls{0};
    static inline std::atomic<int32_t> LiveObjects{0};

    static void reset() noexcept
    {
        AddCalls = 0;
        ReleaseCalls = 0;
        LiveObjects = 0;
    }
};

struct Base
{
    int32_t Tag = 0;
    // mutable: 允许经 const 指针 (IntrusivePtr<Base const>) 修改计数.
    mutable std::atomic<int32_t> RefCount{0}; // 真实引用计数: 归零才允许 delete

    Base() { ++Counters::LiveObjects; }
    virtual ~Base() { --Counters::LiveObjects; }
};

struct Derived final : Base
{
};
struct Unrelated final : Base
{
};

// Derived* 经派生→基类转换命中这些重载; const 版本服务 IntrusivePtr<const ...>.
inline void intrusive_ptr_add_ref(Base* Pointer) noexcept
{
    ++Counters::AddCalls;
    ++Pointer->RefCount;
}
inline void intrusive_ptr_release(Base* Pointer) noexcept
{
    ++Counters::ReleaseCalls;
    if (--Pointer->RefCount == 0)
        delete Pointer;
}
inline void intrusive_ptr_add_ref(Base const* Pointer) noexcept
{
    ++Counters::AddCalls;
    ++Pointer->RefCount;
}
inline void intrusive_ptr_release(Base const* Pointer) noexcept
{
    ++Counters::ReleaseCalls;
    if (--Pointer->RefCount == 0)
        delete Pointer;
}

} // namespace hierarchy

static_assert(std::convertible_to<IntrusivePtr<hierarchy::Derived>, IntrusivePtr<hierarchy::Base>>);
static_assert(std::convertible_to<IntrusivePtr<hierarchy::Derived>, IntrusivePtr<hierarchy::Base const>>);
static_assert(!std::constructible_from<IntrusivePtr<hierarchy::Derived>, IntrusivePtr<hierarchy::Base>>);
static_assert(!std::constructible_from<IntrusivePtr<hierarchy::Derived>, IntrusivePtr<hierarchy::Base const>>);
static_assert(sizeof(IntrusivePtr<hierarchy::Derived>) == sizeof(hierarchy::Derived*));

TEST_CASE(ConvertingConstructionAndAssignment)
{
    hierarchy::Counters::reset();
    {
        IntrusivePtr<hierarchy::Derived> D(new hierarchy::Derived()); // AddCalls=1
        CHECK_EQ(hierarchy::Counters::AddCalls, 1);

        IntrusivePtr<hierarchy::Base> B(D);                 // AddCalls=2 (经 Base*)
        IntrusivePtr<hierarchy::Base const> CB(D);          // AddCalls=3 (经 Base const*)
        IntrusivePtr<hierarchy::Base> B2;
        B2 = D;                                             // AddCalls=4
        IntrusivePtr<hierarchy::Base const> CB2;
        CB2 = D;                                            // AddCalls=5
        CHECK(B.get() == D.get());
        CHECK_EQ(hierarchy::Counters::AddCalls, 5);
        CHECK_EQ(hierarchy::Counters::ReleaseCalls, 0);
        CHECK_EQ(hierarchy::Counters::LiveObjects, 1);

        // 转换移动: 计数不变, 源置空.
        IntrusivePtr<hierarchy::Base> B3(std::move(B));     // AddCalls=5
        CHECK(!B);
        IntrusivePtr<hierarchy::Base> B4;
        B4 = IntrusivePtr<hierarchy::Derived>(new hierarchy::Derived()); // AddCalls=6, 移动赋值 +0
        CHECK(B4);
        CHECK_EQ(hierarchy::Counters::AddCalls, 6);
        CHECK_EQ(hierarchy::Counters::ReleaseCalls, 0);
        CHECK_EQ(hierarchy::Counters::LiveObjects, 2);
    } // D/B3/CB/B2/CB2 各 -1 (对象1), B4 -1 (对象2)
    CHECK_EQ(hierarchy::Counters::AddCalls, 6);
    CHECK_EQ(hierarchy::Counters::ReleaseCalls, 6);
    CHECK_EQ(hierarchy::Counters::LiveObjects, 0);
}

TEST_CASE(PointerCastHelpers)
{
    hierarchy::Counters::reset();
    {
        IntrusivePtr<hierarchy::Base> B(new hierarchy::Derived()); // AddCalls=1
        IntrusivePtr<hierarchy::Base> S = infra::static_pointer_cast<hierarchy::Base>(B);
        IntrusivePtr<hierarchy::Base const> C =
            infra::const_pointer_cast<hierarchy::Base const>(B);
        IntrusivePtr<hierarchy::Derived> D = infra::dynamic_pointer_cast<hierarchy::Derived>(B);
        IntrusivePtr<hierarchy::Unrelated> U = infra::dynamic_pointer_cast<hierarchy::Unrelated>(B);
        IntrusivePtr<hierarchy::Unrelated> U2 =
            infra::dynamic_pointer_cast<hierarchy::Unrelated>(IntrusivePtr<hierarchy::Base>());
        CHECK(S);
        CHECK(C);
        CHECK(D);
        CHECK(!U);  // dynamic_cast 失败: 空指针, 不产生引用
        CHECK(!U2); // 空源: 空指针, 不产生引用
        CHECK_EQ(hierarchy::Counters::AddCalls, 4);
        CHECK_EQ(hierarchy::Counters::ReleaseCalls, 0);

        IntrusivePtr<hierarchy::Base> M(std::move(S)); // +0
        CHECK(!S);
        CHECK_EQ(hierarchy::Counters::AddCalls, 4);
    } // B/C/D/M 各 -1
    CHECK_EQ(hierarchy::Counters::ReleaseCalls, 4);
    CHECK_EQ(hierarchy::Counters::LiveObjects, 0);
}

// ---------------------------------------------------------------------------
// intrusive_ref_counter: 原子 (默认) 与非原子计数
// ---------------------------------------------------------------------------

namespace counted
{

struct AtomicNode final : infra::intrusive_ref_counter<AtomicNode>
{
    static inline std::atomic<int32_t> LiveObjects{0};

    AtomicNode() { ++LiveObjects; }
    // 显式拷贝构造: LiveObjects 追踪的是"对象实例"而非引用计数,
    // 隐式拷贝构造不经过默认构造, 必须自行 +1 (析构恒 -1).
    AtomicNode(AtomicNode const&) { ++LiveObjects; }
    ~AtomicNode() { --LiveObjects; }
};

struct UnsafeNode final : infra::intrusive_ref_counter<UnsafeNode, false>
{
    static inline std::atomic<int32_t> LiveObjects{0};

    UnsafeNode() { ++LiveObjects; }
    UnsafeNode(UnsafeNode const&) { ++LiveObjects; }
    ~UnsafeNode() { --LiveObjects; }
};

} // namespace counted

static_assert(infra::IntrusiveRefCounted<counted::AtomicNode>);
static_assert(infra::IntrusiveRefCounted<counted::UnsafeNode>);
static_assert(sizeof(IntrusivePtr<counted::AtomicNode>) == sizeof(counted::AtomicNode*));

TEST_CASE(IntrusiveRefCounterAtomicLifecycle)
{
    CHECK_EQ(counted::AtomicNode::LiveObjects.load(), 0);
    {
        IntrusivePtr<counted::AtomicNode> P(new counted::AtomicNode(), true);
        CHECK_EQ(P->use_count(), 1u);
        CHECK_EQ(P.get()->use_count(), 1u);
        {
            IntrusivePtr<counted::AtomicNode> Q(P);
            CHECK_EQ(P->use_count(), 2u);
            IntrusivePtr<counted::AtomicNode> R(std::move(Q));
            CHECK(!Q);
            CHECK_EQ(P->use_count(), 2u);
            IntrusivePtr<counted::AtomicNode const> CR(P);
            CHECK_EQ(P->use_count(), 3u);
            CR.reset();
            CHECK_EQ(P->use_count(), 2u);
        }
        CHECK_EQ(P->use_count(), 1u);

        // 拷贝节点本体: 计数重置为 0, 不继承引用.
        {
            counted::AtomicNode Copy(*P);
            CHECK_EQ(Copy.use_count(), 0u);
            CHECK_EQ(P->use_count(), 1u);
        }

        // detach + add_ref=false 接管.
        counted::AtomicNode* const Raw = P.detach();
        CHECK(!P);
        CHECK_EQ(Raw->use_count(), 1u);
        IntrusivePtr<counted::AtomicNode> T(Raw, false);
        CHECK_EQ(Raw->use_count(), 1u);
        CHECK_EQ(counted::AtomicNode::LiveObjects.load(), 1);
    } // T 析构: 计数归零 → delete 节点
    CHECK_EQ(counted::AtomicNode::LiveObjects.load(), 0);
}

TEST_CASE(IntrusiveRefCounterUnsafeLifecycle)
{
    CHECK_EQ(counted::UnsafeNode::LiveObjects.load(), 0);
    {
        IntrusivePtr<counted::UnsafeNode> P(new counted::UnsafeNode());
        CHECK_EQ(P->use_count(), 1u);
        IntrusivePtr<counted::UnsafeNode> Q(P);
        CHECK_EQ(P->use_count(), 2u);
        P.reset(P.get()); // 安全: 临时 +1 与旧引用相抵
        CHECK_EQ(P->use_count(), 2u);
        P = P;            // 自赋值安全
        CHECK_EQ(P->use_count(), 2u);
        Q.reset();
        CHECK_EQ(P->use_count(), 1u);
        P.reset();
        CHECK(!P);
    }
    CHECK_EQ(counted::UnsafeNode::LiveObjects.load(), 0);
}

TEST_CASE(IntrusiveRefCounterThreadedSmoke)
{
    CHECK_EQ(counted::AtomicNode::LiveObjects.load(), 0);
    IntrusivePtr<counted::AtomicNode> Shared(new counted::AtomicNode());
    CHECK_EQ(Shared->use_count(), 1u);

    constexpr int32_t ThreadCount = 8;
    constexpr int32_t LoopCount = 5000;
    std::vector<std::thread> Threads;
    Threads.reserve(static_cast<size_t>(ThreadCount));
    for (int32_t Index = 0; Index < ThreadCount; ++Index)
    {
        Threads.emplace_back([&Shared] {
            for (int32_t Loop = 0; Loop < LoopCount; ++Loop)
            {
                // 多线程并发拷贝同一指针: 引用计数经 std::atomic 增/减.
                IntrusivePtr<counted::AtomicNode> Local(Shared);
            }
        });
    }
    for (std::thread& Thread : Threads)
        Thread.join();

    CHECK_EQ(Shared->use_count(), 1u);
    Shared.reset();
    CHECK_EQ(counted::AtomicNode::LiveObjects.load(), 0);
}

// ---------------------------------------------------------------------------
// 可选: 与 boost::intrusive_ptr 行为对照 (环境中存在 Boost 头文件时自动启用;
// 将 Boost 加入 include path 后 __has_include 生效, 无需任何宏).
// ---------------------------------------------------------------------------

#if defined(__has_include)
#    if __has_include(<boost/intrusive_ptr.hpp>) && __has_include(<boost/smart_ptr/intrusive_ref_counter.hpp>)
#        define PICTOR_INTRUSIVE_PTR_TEST_HAS_BOOST 1
#    endif
#endif

#if defined(PICTOR_INTRUSIVE_PTR_TEST_HAS_BOOST)
#    include <boost/intrusive_ptr.hpp>
#    include <boost/smart_ptr/intrusive_ref_counter.hpp>

// 两者布局一致: 均只保存一个裸指针.
static_assert(sizeof(boost::intrusive_ptr<counted::AtomicNode>) ==
              sizeof(IntrusivePtr<counted::AtomicNode>));

struct BoostCounted final : boost::intrusive_ref_counter<BoostCounted>
{
    static inline std::atomic<int32_t> LiveObjects{0};

    BoostCounted() { ++LiveObjects; }
    ~BoostCounted() { --LiveObjects; }
};

TEST_CASE(BoostIntrusivePtrInterop)
{
    // infra 的计数器类型可直接由 boost::intrusive_ptr 管理 (ADL 协议一致).
    {
        IntrusivePtr<counted::AtomicNode> A(new counted::AtomicNode());
        CHECK_EQ(A->use_count(), 1u);
        {
            boost::intrusive_ptr<counted::AtomicNode> B(A.get());
            CHECK_EQ(A->use_count(), 2u);
            B.reset();
            CHECK_EQ(A->use_count(), 1u);
        }
        A.reset();
        CHECK_EQ(counted::AtomicNode::LiveObjects.load(), 0);
    }

    // boost::intrusive_ref_counter 派生类型可直接由 infra::IntrusivePtr 管理.
    {
        IntrusivePtr<BoostCounted> P(new BoostCounted());
        CHECK_EQ(P->use_count(), 1u);
        boost::intrusive_ptr<BoostCounted> Q(P.get());
        CHECK_EQ(P->use_count(), 2u);
        P.reset();
        Q.reset();
        CHECK_EQ(BoostCounted::LiveObjects.load(), 0);
    }
}
#endif
