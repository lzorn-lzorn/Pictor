// HandlePoolTests.cpp — infra 世代句柄池(Handle / HandlePool)测试.
//
// 覆盖 [功能语义] 与 [显式契约](见 functions/HandlePool.hpp 头注释):
//   生命周期 / 空闲链表复用 / 世代推进 / 三重校验 / clear 全失效 /
//   无效句柄哨兵 / 哈希与标准容器 / 指针稳定性(默认 vector 增长失效,
//   deque 变体跨增长稳定)/ move-only 值类型 / const 访问.

#include "TestFramework.h"

#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>

#include <deque>
#include <memory>
#include <unordered_map>

namespace {

struct TestTag {};
struct OtherTag {};

} // namespace

// ---- 1. 生命周期与基本寻址 ----
PICTOR_TEST_CASE(HandlePool_CreateGetDestroy)
{
    infra::HandlePool<TestTag, int> Pool;

    infra::Handle<TestTag> const H = Pool.create(42);
    PICTOR_CHECK(H.isValid());
    PICTOR_CHECK(Pool.isAlive(H));
    PICTOR_CHECK(Pool.get(H) != nullptr);
    PICTOR_CHECK_EQ(*Pool.get(H), 42);
    PICTOR_CHECK_EQ(Pool.size(), 1u);
    PICTOR_CHECK(!Pool.empty());

    Pool.destroy(H);
    PICTOR_CHECK(!Pool.isAlive(H));
    PICTOR_CHECK(Pool.get(H) == nullptr);
    PICTOR_CHECK_EQ(Pool.size(), 0u);
    PICTOR_CHECK(Pool.empty());
}

// ---- 2. 空闲链表复用 + 世代推进 + 旧句柄失效 ----
PICTOR_TEST_CASE(HandlePool_SlotReuseInvalidatesStale)
{
    infra::HandlePool<TestTag, int> Pool;

    infra::Handle<TestTag> const H1 = Pool.create(1);
    infra::Handle<TestTag> const H2 = Pool.create(2);
    PICTOR_CHECK_NE(H1.Index, H2.Index);   // 首次分配占用不同槽位
    PICTOR_CHECK_EQ(H1.Epoch, 1u);         // 世代从 1 起步(0 保留)

    Pool.destroy(H1);

    infra::Handle<TestTag> const H3 = Pool.create(3);
    PICTOR_CHECK_EQ(H3.Index, H1.Index);   // 空闲链表复用同一槽位
    PICTOR_CHECK_GT(H3.Epoch, H1.Epoch);   // 世代已推进
    PICTOR_CHECK(Pool.isAlive(H3));
    PICTOR_CHECK(!Pool.isAlive(H1));       // 旧句柄确定性失效
    PICTOR_CHECK(Pool.get(H1) == nullptr);
    PICTOR_CHECK_EQ(*Pool.get(H3), 3);
    PICTOR_CHECK_EQ(Pool.size(), 2u);
}

// ---- 3. 无效句柄(默认构造 / 越界 / 世代不符) ----
PICTOR_TEST_CASE(HandlePool_InvalidHandles)
{
    infra::HandlePool<TestTag, int> Pool;
    infra::Handle<TestTag> const Default;
    PICTOR_CHECK(!Default.isValid());
    PICTOR_CHECK(!Pool.isAlive(Default));
    PICTOR_CHECK(Pool.get(Default) == nullptr);

    infra::Handle<TestTag> const H = Pool.create(9);
    // 世代篡改 → 失效
    infra::Handle<TestTag> const Tampered{H.Index, H.Epoch + 1};
    PICTOR_CHECK(!Pool.isAlive(Tampered));
    PICTOR_CHECK(Pool.get(Tampered) == nullptr);
    // 越界索引 → 失效
    infra::Handle<TestTag> const OutOfRange{infra::HandleInvalidIndex - 1, 1};
    PICTOR_CHECK(!Pool.isAlive(OutOfRange));

    // 对无效句柄 destroy 是 no-op(不影响存活对象)
    Pool.destroy(Tampered);
    Pool.destroy(Default);
    PICTOR_CHECK(Pool.isAlive(H));
    PICTOR_CHECK_EQ(*Pool.get(H), 9);
    PICTOR_CHECK_EQ(Pool.size(), 1u);
}

// ---- 4. clear: 全池失效 + 世代推进 + 槽位保留复用 ----
PICTOR_TEST_CASE(HandlePool_ClearInvalidatesAll)
{
    infra::HandlePool<TestTag, int> Pool;
    infra::Handle<TestTag> const H1 = Pool.create(1);
    infra::Handle<TestTag> const H2 = Pool.create(2);
    PICTOR_CHECK_EQ(Pool.size(), 2u);

    Pool.clear();
    PICTOR_CHECK(!Pool.isAlive(H1));
    PICTOR_CHECK(!Pool.isAlive(H2));
    PICTOR_CHECK_EQ(Pool.size(), 0u);

    // 槽位存储保留: 再创建复用原槽位且世代继续推进。空闲链表在 clear 后
    // 按升序重建、create 从尾端弹出(LIFO) → 先复用最大索引槽位(H2 的槽)。
    infra::Handle<TestTag> const H3 = Pool.create(3);
    PICTOR_CHECK_EQ(H3.Index, H2.Index);
    PICTOR_CHECK_GT(H3.Epoch, H2.Epoch);
    PICTOR_CHECK_EQ(Pool.size(), 1u);
}

// ---- 5. 哈希与标准容器集成(std::hash 特化 + HandleHasher) ----
PICTOR_TEST_CASE(HandlePool_HashAndStdContainers)
{
    infra::HandlePool<TestTag, int> Pool;
    infra::Handle<TestTag> const H1 = Pool.create(1);
    infra::Handle<TestTag> const H2 = Pool.create(2);

    // 等价句柄哈希一致(拷贝)
    PICTOR_CHECK_EQ(infra::HandleHasher<TestTag>{}(H1),
                    infra::HandleHasher<TestTag>{}(infra::Handle<TestTag>{H1}));
    PICTOR_CHECK_EQ(std::hash<infra::Handle<TestTag>>{}(H1),
                    infra::HandleHasher<TestTag>{}(H1));

    // 直接用于 unordered_map(std::hash 特化)
    std::unordered_map<infra::Handle<TestTag>, int> Map;
    Map[H1] = 10;
    Map[H2] = 20;
    PICTOR_CHECK_EQ(Map.size(), 2u);
    PICTOR_CHECK_EQ(Map.at(H1), 10);
    PICTOR_CHECK_EQ(Map.at(H2), 20);
}

// ---- 6. Tag 类型隔离(同索引不同 Tag 互不串池) ----
PICTOR_TEST_CASE(HandlePool_TagTypeIsolation)
{
    infra::HandlePool<TestTag, int> A;
    infra::HandlePool<OtherTag, int> B;
    infra::Handle<TestTag> const HA = A.create(1);
    infra::Handle<OtherTag> const HB = B.create(2);
    PICTOR_CHECK_EQ(HA.Index, HB.Index);   // 各自 0 号槽位
    // 不同 Tag 句柄不可互查(编译期隔离; 运行时语义各自独立)
    static_assert(!std::is_same_v<infra::Handle<TestTag>, infra::Handle<OtherTag>>);
    PICTOR_CHECK(A.isAlive(HA));
    PICTOR_CHECK(B.isAlive(HB));
}

// ---- 7. 指针稳定性契约: 默认 vector 增长失效 / deque 变体跨增长稳定 ----
PICTOR_TEST_CASE(HandlePool_PointerStabilityContract)
{
    // deque 变体: 元素引用跨增长稳定(显式契约 2)
    infra::HandlePool<TestTag, int, std::deque> Stable;
    infra::Handle<TestTag> const HS = Stable.create(7);
    int* const Pinned = Stable.get(HS);
    for (int I = 0; I < 128; ++I) {
        (void)Stable.create(I);           // 触发多次增长
    }
    PICTOR_CHECK_EQ(*Pinned, 7);          // 指针跨增长仍有效
    PICTOR_CHECK_EQ(*Stable.get(HS), 7);

    // 默认 vector 变体: 语义上仍正确, 只是 T* 在增长后可能失效 —— 测试只
    // 断言"句柄寻址"这一稳定路径, 指针稳定性由文档契约约束。
    infra::HandlePool<TestTag, int> Default;
    infra::Handle<TestTag> const HD = Default.create(3);
    for (int I = 0; I < 64; ++I) {
        (void)Default.create(I);
    }
    PICTOR_CHECK_EQ(*Default.get(HD), 3); // 按句柄重取, 与指针缓存无关
}

// ---- 8. move-only 值类型与 const 访问 ----
PICTOR_TEST_CASE(HandlePool_MoveOnlyAndConstAccess)
{
    infra::HandlePool<TestTag, std::unique_ptr<int>> Pool;
    infra::Handle<TestTag> const H = Pool.create(std::make_unique<int>(5));
    PICTOR_CHECK(Pool.get(H) != nullptr);
    PICTOR_CHECK_EQ(**Pool.get(H), 5);

    infra::HandlePool<TestTag, std::unique_ptr<int>> const& ConstPool = Pool;
    PICTOR_CHECK(ConstPool.get(H) != nullptr);
    PICTOR_CHECK_EQ(**ConstPool.get(H), 5);
    PICTOR_CHECK(ConstPool.isAlive(H));

    Pool.destroy(H);
    PICTOR_CHECK_EQ(Pool.size(), 0u);
}
