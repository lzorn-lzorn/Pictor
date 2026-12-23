#pragma once
// ============================================================================
// Bvh.hpp — 场景加速结构: BvhNode + 增量插入/移除/refit(W3)
// ============================================================================
//
// 依据: 渲染线程数据表示与通道设计报告 §4.1(BvhNode 布局照抄)。
// 一棵 Bvh = 单个 std::vector<BvhNode> 的二叉树:
//   * 叶节点   —— 一个槽位实例的包围盒: FirstLeaf = 槽位, LeafCount = 1;
//   * 内部节点 —— Left/Right 两个孩子(含叶), Bounds 恒等于两孩子盒的并集;
//   * 每个节点带 Parent 上溯链, refit 只沿"动过的叶"的祖先上浮(O(深度));
//   * Root 成员显式记录根节点(根不保证在 0 号索引, 移除折叠时根会换位)。
//
// 与报告结构体的差异说明: BvhNode 布局与报告逐字段一致; 叶/内部节点区分与
// 节点空闲栈是维护树必需的元数据, 放在 Bvh 类的平行数组里(RenderScene 的
// DynamicBvh/StaticBvh 成员因此是 Bvh 而非裸 vector<BvhNode> —— 唯一偏差)。
//
// 使用约定(RenderScene 内部):
//   * 动态对象: 每帧 refit 上浮(refitFrom 仅动过的叶);
//   * 静态对象: 建一次, 不参与逐帧 refit; 结构变更(增/删)后整树重建
//     (RenderScene::rebuildStaticBvh)。

#include <infra/math/Geometry.hpp>

#include <cstdint>
#include <vector>

namespace pictor::mirfak::scene {

// ============================================================================
// BvhNode — 二叉树节点(报告 §4.1 布局照抄)
// ============================================================================

struct BvhNode
{
    infra::AABB Bounds;
    uint32_t Parent;
    // 报告 §4.1 布局照抄: 叶/内部节点共用 8B 区。评审修复(L2): 匿名
    // union 内嵌匿名结构是 MSVC C4201 非标准扩展, 改为具名嵌套结构 ——
    // 标准 C++ 匿名 union 包两个具名 struct, 布局不变(仍 8B 联合,
    // .Internal.Left/.Right 与 .Leaf.FirstLeaf 逐字段可访问)。
    union
    {
        // 标准 C++: 匿名 union 的成员必须是数据成员。用"匿名 struct + 具名
        // 数据成员"形式 —— 此前 `struct X {..};` 是类型声明(union 无数据
        // 成员, 布局破坏), 已修正; 布局不变(仍 8B 联合, .Internal.Left/
        // .Right 与 .Leaf.FirstLeaf 逐字段可访问)。
        struct { uint32_t Left, Right; } Internal;          // 内部节点: 两个孩子
        struct { uint32_t FirstLeaf; uint32_t _pad; } Leaf; // 叶节点: 槽位 + 保留位(报告布局)
    };
};
static_assert(sizeof(BvhNode) == 36, "BvhNode 布局按报告 §4.1 固定(24+4+8)");

// ============================================================================
// Bvh — 增量二叉包围盒树
// ============================================================================

class Bvh
{
public:
    static constexpr uint32_t InvalidNode = ~0u;

    /** @brief 清空整树(叶/内部节点与空闲栈全部释放)。 */
    void clear() noexcept;

    [[nodiscard]] bool empty() const noexcept { return Root == InvalidNode; }
    [[nodiscard]] uint32_t root() const noexcept { return Root; }

    /**
     * @brief 插入叶节点(SAH 贪心下行选兄弟), 返回叶节点索引。
     * @param Box 叶包围盒(世界空间)
     * @param Slot 对应槽位(写入叶节点 FirstLeaf, 供剔除遍历回查)
     * @return 新叶节点索引; 该索引写入 RSceneInstance::BvhLeaf
     */
    [[nodiscard]] uint32_t insertLeaf(infra::AABB const& Box, uint32_t Slot);

    /** @brief 移除叶节点: 兄弟上提, 父节点回收, 自祖父起 refit 上浮。 */
    void removeLeaf(uint32_t LeafNode) noexcept;

    /** @brief 仅改写叶盒(不 refit; 上浮由 refitFrom 逐帧批量做)。 */
    void updateLeafBounds(uint32_t LeafNode, infra::AABB const& Box) noexcept;

    /**
     * @brief 自给定节点起沿 Parent 链上浮 refit(仅动过的叶调用)。
     * @note 对陈旧/已回收索引幂等无害(边界内防御; 任何节点起跳都只重算
     *       内部节点并集, 叶盒本身不动)。
     */
    void refitFrom(uint32_t Node) noexcept;

    /** @brief 全量 refit(自全部叶节点上浮, O(n·深度); 调试/静态兜底用)。 */
    void refitAll() noexcept;

    [[nodiscard]] bool isLeaf(uint32_t Node) const noexcept
    {
        return Node < IsLeafFlags.size() && IsLeafFlags[Node] != 0;
    }

    [[nodiscard]] BvhNode const& node(uint32_t Node) const noexcept { return Nodes[Node]; }

    /** @brief 节点数组(只读; 测试/调试遍历用)。 */
    [[nodiscard]] std::vector<BvhNode> const& nodes() const noexcept { return Nodes; }

private:
    [[nodiscard]] uint32_t allocNode(bool Leaf) noexcept;
    void freeNode(uint32_t Node) noexcept;
    [[nodiscard]] static float surfaceArea(infra::AABB const& Box) noexcept;
    [[nodiscard]] static float growthCost(infra::AABB const& Existing, infra::AABB const& Box) noexcept;

    std::vector<BvhNode> Nodes;
    std::vector<uint8_t> IsLeafFlags;    // 与 Nodes 平行的叶/内部标记(报告布局外元数据)
    std::vector<uint32_t> FreeNodes;     // 节点空闲栈(LIFO 复用)
    uint32_t Root{InvalidNode};
};

} // namespace pictor::mirfak::scene
