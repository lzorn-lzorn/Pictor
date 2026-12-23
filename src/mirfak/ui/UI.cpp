// UI.cpp — UI 绘制协议实现(矩形 → 顶点/索引/命令)。
// ============================================================================
//
// PushRect 把逻辑矩形摊平成 4 顶点 + 6 索引并追加一条绘制命令;
// UIDrawList::Validate 是调试合同: 顶点/索引区间不越界、索引成三角形、
// 命令区间自 0 起连续覆盖。命令不合并(与上一命令同 Clip 也直接追加),
// 保持生产端结构简单。

#include <mirfak/ui/UI.hpp>

#include <cassert>

namespace pictor::mirfak::ui {

void pushRect(UIDrawList& List, Rect Bounds, infra::LinearColor4D Color,
              std::optional<Rect> Clip, float CornerRadius, uint32_t TextureSlot, bool Textured)
{
    // 评审修复: 负/NaN 尺寸产出反向与非有限顶点(下游 AABB/scissor/正交投影
    // 全乱) —— debug 断言暴露调用方缺陷, 运行时跳过; 零面积矩形不产生几何。
    // 注: !(W >= 0) 同时捕获负值与 NaN(比较恒 false)。
    if (!(Bounds.Width >= 0.0f) || !(Bounds.Height >= 0.0f)) {
        assert(false && "pushRect: 矩形尺寸为负或 NaN");
        return;
    }
    if (Bounds.Width == 0.0f || Bounds.Height == 0.0f) {
        return;
    }

    uint32_t const FirstVertex = static_cast<uint32_t>(List.Vertices.size());
    uint32_t const FirstIndex  = static_cast<uint32_t>(List.Indices.size());

    // 4 顶点: 四角位置 + UV(0,0)(1,0)(1,1)(0,1) + 同色
    List.Vertices.push_back(UIVertex{Bounds.X, Bounds.Y, 0.0f, 0.0f, Color.r(), Color.g(), Color.b(), Color.a()});
    List.Vertices.push_back(UIVertex{Bounds.right(), Bounds.Y, 1.0f, 0.0f, Color.r(), Color.g(), Color.b(), Color.a()});
    List.Vertices.push_back(UIVertex{Bounds.right(), Bounds.bottom(), 1.0f, 1.0f, Color.r(), Color.g(), Color.b(), Color.a()});
    List.Vertices.push_back(UIVertex{Bounds.X, Bounds.bottom(), 0.0f, 1.0f, Color.r(), Color.g(), Color.b(), Color.a()});

    // 6 索引: (0,1,2) (0,2,3)
    List.Indices.push_back(FirstVertex + 0);
    List.Indices.push_back(FirstVertex + 1);
    List.Indices.push_back(FirstVertex + 2);
    List.Indices.push_back(FirstVertex + 0);
    List.Indices.push_back(FirstVertex + 2);
    List.Indices.push_back(FirstVertex + 3);

    // 追加一条命令(不合并; ShaderId 恒 0 = 内建 ui_rect)
    List.Commands.push_back(UIDrawCommand{
        .FirstVertex  = FirstVertex,
        .VertexCount  = 4,
        .FirstIndex   = FirstIndex,
        .IndexCount   = 6,
        .Clip         = Clip,
        .TextureSlot  = TextureSlot,
        .ShaderId     = 0,
        .CornerRadius = CornerRadius,
        .Textured     = Textured,
    });

    // 注: List.Changed 由生产端维护(跨线程归属契约见 UI.hpp), 追加命令
    // 本身不覆盖该标志。
}

bool UIDrawList::validate() const noexcept
{
    if (Commands.empty()) {
        return true;
    }

    uint32_t ExpectedVertex = 0; // 上一命令顶点区间的终点(= 下一命令起点)
    uint32_t ExpectedIndex  = 0;
    for (UIDrawCommand const& Cmd : Commands) {
        // 索引必须组成完整三角形
        if (Cmd.IndexCount % 3 != 0) {
            return false;
        }
        // 命令区间连续覆盖(逐条验证: 起点必须等于上一条终点)
        if (Cmd.FirstVertex != ExpectedVertex || Cmd.FirstIndex != ExpectedIndex) {
            return false;
        }
        // 顶点/索引区间不得越界(先做溢出安全比较)
        if (Cmd.VertexCount > Vertices.size() || Cmd.FirstVertex > Vertices.size() - Cmd.VertexCount) {
            return false;
        }
        if (Cmd.IndexCount > Indices.size() || Cmd.FirstIndex > Indices.size() - Cmd.IndexCount) {
            return false;
        }
        ExpectedVertex = Cmd.FirstVertex + Cmd.VertexCount;
        ExpectedIndex  = Cmd.FirstIndex + Cmd.IndexCount;
    }
    return true;
}

} // namespace pictor::mirfak::ui
