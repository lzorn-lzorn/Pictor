// ============================================================================
// DebugDraw.cpp — 调试几何(线段列表)
// ============================================================================
//
// 帧内收集线段(直线/包围盒/视锥/网格), 供 SceneRenderGraph 的调试 Pass
// 以 LineList 拓扑绘制(scene_unlit 着色器, 法线恒 0 → 纯环境光 = 顶点色)。
//
// 约定:
//   * addAABB: 8 角点按位组合(位 0/1/2 选 X/Y/Z 的 Min/Max) → 12 条边;
//   * addFrustum: Frustum 存 6 个朝内平面(0=左 1=右 2=底 3=顶 4=近 5=远),
//     8 角点 = 三平面交点(Cramer 法则), 近/远面各 4 条边 + 4 条连接边;
//     平面退化(行列式≈0, 如无限远平面)时 stderr 提示一次并放弃绘制;
//   * addGrid: 以原点为中心、范围 [-H, H] 的 XZ 网格, 每方向
//     round(2H/Step)+1 条线(Step 整除时为奇数), 总数上限 256 条防爆。

#include <mirfak/scene/DebugDraw.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <optional>

namespace pictor::mirfak::scene {

void DebugDrawList::addLine(infra::Vec3f From, infra::Vec3f To, infra::LinearColor4D Color)
{
    Lines.push_back(DebugLine {From, To, Color});
}

void DebugDrawList::addAABB(infra::AABB const& Box, infra::LinearColor4D Color)
{
    // 8 角点: 位 0/1/2 分别选择 X/Y/Z 的 Min/Max。
    std::array<infra::Vec3f, 8> Corners;
    for (int I = 0; I < 8; ++I) {
        Corners[static_cast<size_t>(I)] = infra::Vec3f {
            (I & 1) ? Box.Max.x() : Box.Min.x(),
            (I & 2) ? Box.Max.y() : Box.Min.y(),
            (I & 4) ? Box.Max.z() : Box.Min.z(),
        };
    }
    // 12 条边: 每条轴 4 条(其余两轴固定)。
    static constexpr std::array<std::array<int, 2>, 12> Edges {{
        {0, 1}, {2, 3}, {4, 5}, {6, 7}, // X 方向
        {0, 2}, {1, 3}, {4, 6}, {5, 7}, // Y 方向
        {0, 4}, {1, 5}, {2, 6}, {3, 7}, // Z 方向
    }};
    for (std::array<int, 2> const& Edge : Edges) {
        addLine(Corners[static_cast<size_t>(Edge[0])], Corners[static_cast<size_t>(Edge[1])], Color);
    }
}

void DebugDrawList::addFrustum(infra::Frustum const& Frustum, infra::LinearColor4D Color)
{
    // 三平面交点(Cramer 法则): n_i·p + d_i = 0,
    //   p = (-d_A·(n_B×n_C) - d_B·(n_C×n_A) - d_C·(n_A×n_B)) / (n_A·(n_B×n_C))
    auto Intersect = [](infra::Plane const& A, infra::Plane const& B, infra::Plane const& C,
                        std::optional<infra::Vec3f>& Out) -> bool {
        infra::Vec3f const CrossBC = infra::Vec3f::cross(B.Normal, C.Normal);
        float const Det = A.Normal.dot(CrossBC);
        if (std::abs(Det) <= infra::Epsilon) {
            return false; // 三平面(近似)共线/平行 → 角点退化
        }
        infra::Vec3f const CrossCA = infra::Vec3f::cross(C.Normal, A.Normal);
        infra::Vec3f const CrossAB = infra::Vec3f::cross(A.Normal, B.Normal);
        Out = (CrossBC * -A.D + CrossCA * -B.D + CrossAB * -C.D) / Det;
        return true;
    };

    // 8 角点 = {左右} × {底顶} × {近远} 的三平面交点组合。
    static constexpr std::array<std::array<int, 3>, 8> CornerPlanes {{
        {0, 2, 4}, {1, 2, 4}, {0, 3, 4}, {1, 3, 4}, // 近面: LBN, RBN, LTN, RTN
        {0, 2, 5}, {1, 2, 5}, {0, 3, 5}, {1, 3, 5}, // 远面: LBF, RBF, LTF, RTF
    }};
    std::array<infra::Vec3f, 8> Corners;
    bool Degenerate = false;
    for (size_t I = 0; I < 8; ++I) {
        std::array<int, 3> const& P = CornerPlanes[I];
        std::optional<infra::Vec3f> Point;
        if (!Intersect(Frustum.Planes[static_cast<size_t>(P[0])],
                       Frustum.Planes[static_cast<size_t>(P[1])],
                       Frustum.Planes[static_cast<size_t>(P[2])], Point)) {
            Degenerate = true;
            break;
        }
        Corners[I] = *Point;
    }
    if (Degenerate) {
        // 结构不支持(平面退化, 如 infinite far plane): 提示一次并降级为不画。
        // 评审修复(L13): static bool WarnedOnce 的读改写非线程安全(本类可能
        // 被多线程调用), 改用 std::once_flag + std::call_once。
        static std::once_flag WarnedOnceFlag;
        std::call_once(WarnedOnceFlag, [] {
            std::fprintf(stderr, "[DebugDraw] addFrustum: 视锥平面退化, 无法求 8 角点, 已跳过绘制(仅提示一次)\n");
        });
        return;
    }

    // 12 条边: 近面 4 + 远面 4 + 连接 4。
    static constexpr std::array<std::array<int, 2>, 12> Edges {{
        {0, 1}, {1, 3}, {3, 2}, {2, 0}, // 近
        {4, 5}, {5, 7}, {7, 6}, {6, 4}, // 远
        {0, 4}, {1, 5}, {2, 6}, {3, 7}, // 连接
    }};
    for (std::array<int, 2> const& Edge : Edges) {
        addLine(Corners[static_cast<size_t>(Edge[0])], Corners[static_cast<size_t>(Edge[1])], Color);
    }
}

void DebugDrawList::addGrid(float HalfExtent, float Step, infra::LinearColor4D Color)
{
    // 非法步长/范围直接返回, 防除零与无限循环。
    if (!(Step > 0.0f) || !(HalfExtent > 0.0f)) {
        return;
    }

    // 每方向 round(2H/Step)+1 条线; 上限 256 条(每方向 128)防爆。
    // 双精度计算并先比上限, 避免极小步长下 lround 溢出/回绕。
    constexpr uint32_t MaxLinesTotal = 256;
    constexpr uint32_t MaxPerDirection = MaxLinesTotal / 2;
    double const LinesPerDirection = 2.0 * static_cast<double>(HalfExtent) / static_cast<double>(Step);
    uint32_t Count = MaxPerDirection;
    if (LinesPerDirection < static_cast<double>(MaxPerDirection - 1)) {
        Count = static_cast<uint32_t>(std::lround(LinesPerDirection)) + 1;
    }

    for (uint32_t I = 0; I < Count; ++I) {
        // 钳到边界: 步长不能整除时最后一条线落在 ±H 上。
        float const T = std::clamp(-HalfExtent + Step * static_cast<float>(I), -HalfExtent, HalfExtent);
        addLine(infra::Vec3f {T, 0.0f, -HalfExtent}, infra::Vec3f {T, 0.0f, HalfExtent}, Color);       // 平行 Z
        addLine(infra::Vec3f {-HalfExtent, 0.0f, T}, infra::Vec3f {HalfExtent, 0.0f, T}, Color);       // 平行 X
    }
}

} // namespace pictor::mirfak::scene
