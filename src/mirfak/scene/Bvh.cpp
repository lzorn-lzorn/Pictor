// ============================================================================
// Bvh.cpp — 增量二叉包围盒树实现(W3)
// ============================================================================
//
// 算法要点(报告 §4.1 / 参照 Godot 动态 BVH):
//   * insertLeaf: 自根 SAH 贪心下行 —— 每一步选"并入新盒后表面积增长最小"
//     的孩子, 直到叶; 在该叶处创建内部节点接新叶, 随后沿 Parent 链 refit;
//   * removeLeaf: 兄弟节点上提顶替父节点, 父节点回收, 自祖父 refit 上浮;
//   * 不变量: 任意内部节点 Bounds == 其两孩子 Bounds 的并集(逐位精确,
//     因为并集是分量 min/max, 重算结果一致) —— 单测据此校验保守性;
//   * 每次移除最多令树高 +1, 树始终有效(无平衡保证, 静态树整树重建兜底)。
//
// 线程契约: 单所有者(渲染线程); 无锁、不可拷贝。所有访问由 RenderScene
// 的 drainCommands/refitDynamicBvh/cull 串行调用。

#include <mirfak/scene/Bvh.hpp>

namespace pictor::mirfak::scene {

// ----------------------------------------------------------------------------

void Bvh::clear() noexcept
{
    Nodes.clear();
    IsLeafFlags.clear();
    FreeNodes.clear();
    Root = InvalidNode;
}

uint32_t Bvh::allocNode(bool Leaf) noexcept
{
    uint32_t Index;
    if (!FreeNodes.empty()) {
        Index = FreeNodes.back();
        FreeNodes.pop_back();
    }
    else {
        Index = static_cast<uint32_t>(Nodes.size());
        Nodes.emplace_back();
        IsLeafFlags.push_back(0);
    }
    IsLeafFlags[Index] = Leaf ? 1 : 0;
    return Index;
}

void Bvh::freeNode(uint32_t Node) noexcept
{
    if (Node >= Nodes.size()) {
        return; // 防御: 无效索引(不应发生)
    }
    IsLeafFlags[Node] = 0;
    FreeNodes.push_back(Node);
}

float Bvh::surfaceArea(infra::AABB const& Box) noexcept
{
    infra::Vec3f const Size = Box.size();
    return 2.0f * (Size.x() * Size.y() + Size.y() * Size.z() + Size.z() * Size.x());
}

float Bvh::growthCost(infra::AABB const& Existing, infra::AABB const& Box) noexcept
{
    return surfaceArea(Existing.united(Box)) - surfaceArea(Existing);
}

uint32_t Bvh::insertLeaf(infra::AABB const& Box, uint32_t Slot)
{
    // 1) 建叶节点(叶: FirstLeaf = 槽位; 第二 4B 为报告布局保留位)。
    uint32_t const Leaf = allocNode(true);
    Nodes[Leaf].Bounds = Box;
    Nodes[Leaf].Parent = InvalidNode;
    Nodes[Leaf].Leaf.FirstLeaf = Slot;

    // 2) 空树: 该叶即根。
    if (Root == InvalidNode) {
        Root = Leaf;
        return Leaf;
    }

    // 3) SAH 贪心下行选兄弟叶。
    uint32_t Sibling = Root;
    while (!isLeaf(Sibling)) {
        uint32_t const Left = Nodes[Sibling].Internal.Left;
        uint32_t const Right = Nodes[Sibling].Internal.Right;
        float const CostLeft = growthCost(Nodes[Left].Bounds, Box);
        float const CostRight = growthCost(Nodes[Right].Bounds, Box);
        if (CostLeft != CostRight) {
            Sibling = CostLeft < CostRight ? Left : Right;
        }
        else {
            // 增长相同: 取自身表面积较小者(树更平衡的启发)。
            Sibling = surfaceArea(Nodes[Left].Bounds) <= surfaceArea(Nodes[Right].Bounds)
                          ? Left : Right;
        }
    }

    // 4) 在兄弟叶处创建内部节点 {Sibling, Leaf} 并顶替其位置。
    uint32_t const Parent = Nodes[Sibling].Parent;
    uint32_t const Internal = allocNode(false);
    Nodes[Internal].Bounds = Nodes[Sibling].Bounds.united(Box);
    Nodes[Internal].Internal.Left = Sibling;
    Nodes[Internal].Internal.Right = Leaf;
    Nodes[Internal].Parent = Parent;
    Nodes[Sibling].Parent = Internal;
    Nodes[Leaf].Parent = Internal;

    if (Parent == InvalidNode) {
        Root = Internal;
    }
    else if (Nodes[Parent].Internal.Left == Sibling) {
        Nodes[Parent].Internal.Left = Internal;
    }
    else {
        Nodes[Parent].Internal.Right = Internal;
    }

    // 5) 自新内部节点之父上浮 refit。
    refitFrom(Parent);
    return Leaf;
}

void Bvh::removeLeaf(uint32_t LeafNode) noexcept
{
    if (LeafNode >= Nodes.size() || !isLeaf(LeafNode)) {
        return; // 防御: 无效/已回收索引
    }
    if (Root == LeafNode) {
        clear(); // 仅剩该叶: 整树清空
        return;
    }

    uint32_t const Parent = Nodes[LeafNode].Parent;
    uint32_t const Sibling = (Nodes[Parent].Internal.Left == LeafNode)
                                 ? Nodes[Parent].Internal.Right
                                 : Nodes[Parent].Internal.Left;
    uint32_t const GrandParent = Nodes[Parent].Parent;

    // 兄弟上提顶替父节点; 祖父的子链接改指兄弟。
    Nodes[Sibling].Parent = GrandParent;
    if (GrandParent == InvalidNode) {
        Root = Sibling;
    }
    else if (Nodes[GrandParent].Internal.Left == Parent) {
        Nodes[GrandParent].Internal.Left = Sibling;
    }
    else {
        Nodes[GrandParent].Internal.Right = Sibling;
    }

    freeNode(LeafNode);
    freeNode(Parent);

    // 自祖父上浮 refit(兄弟之上已改, 但父链并集需重算)。
    refitFrom(GrandParent);
}

void Bvh::updateLeafBounds(uint32_t LeafNode, infra::AABB const& Box) noexcept
{
    if (LeafNode >= Nodes.size() || !isLeaf(LeafNode)) {
        return; // 防御: 陈旧索引(叶已随 Destroy 移除/回收)
    }
    Nodes[LeafNode].Bounds = Box;
}

void Bvh::refitFrom(uint32_t Node) noexcept
{
    while (Node != InvalidNode) {
        if (Node >= Nodes.size()) {
            break; // 防御: 陈旧脏索引(树已清空/收缩)
        }
        if (!IsLeafFlags[Node]) {
            // 内部节点: 重算 = 两孩子盒的并集(叶盒由命令/调用方保证最新)。
            Nodes[Node].Bounds = Nodes[Nodes[Node].Internal.Left].Bounds
                                     .united(Nodes[Nodes[Node].Internal.Right].Bounds);
        }
        Node = Nodes[Node].Parent;
    }
}

void Bvh::refitAll() noexcept
{
    // 自每个叶节点上浮: 每个内部节点至少被其子树内的某个叶覆盖到;
    // 同节点多次重算幂等(并集重算结果一致)。
    for (uint32_t Index = 0; Index < IsLeafFlags.size(); ++Index) {
        if (IsLeafFlags[Index] != 0) {
            refitFrom(Index);
        }
    }
}

} // namespace pictor::mirfak::scene
