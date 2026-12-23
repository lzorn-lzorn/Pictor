// ============================================================================
// Primitives.cpp — 基础几何体生成(立方体 / UV 球 / 二十面体球 / 平面)
// ============================================================================
//
// 几何约定(与 Primitives.hpp 一致):
//   * 右手系, Y 轴向上; 全部三角形从外侧看为逆时针(CCW)绕序, 与 RHI
//     默认 FrontFace::CounterClockwise 一致;
//   * 法线单位化且指向外(立方体每面独立法线 → 硬边);
//   * 顶点色全白, 材质着色由 MeshComponent::BaseColor 提供。
//
// 立方体面参数化统一使用右手三元组 (N, U, V)(U × V = N): 四个角点按
//   P0 = N+U+V, P1 = N-U+V, P2 = N-U-V, P3 = N+U-V   (× HalfExtent)
// 顺序给出 —— 从 N 一侧观察为 CCW; 索引 (0,1,2) + (0,2,3)。

#include <mirfak/scene/Primitives.hpp>

#include <array>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace pictor::mirfak::scene {

namespace {

constexpr float White = 1.0f; // 顶点色全白

/** @brief 按 (N, U, V) 右手三元组生成一面(4 顶点 + 2 三角形, 法线 = N)。 */
void pushFace(std::vector<VertexPositionNormalColor>& Vertices, std::vector<uint32_t>& Indices,
              infra::Vec3f const& Normal, infra::Vec3f const& U, infra::Vec3f const& V,
              float HalfExtent)
{
    infra::Vec3f const Corners[4] {
        (Normal + U + V) * HalfExtent,
        (Normal - U + V) * HalfExtent,
        (Normal - U - V) * HalfExtent,
        (Normal + U - V) * HalfExtent,
    };
    uint32_t const Base = static_cast<uint32_t>(Vertices.size());
    // v2: 每面 4 角 UV 展开为 [0,1]²(角序 P0..P3 与 UV 角一一对应)。
    float const Uvs[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    for (uint32_t I = 0; I < 4; ++I) {
        infra::Vec3f const& Corner = Corners[I];
        Vertices.push_back(VertexPositionNormalColor {
            Corner.x(), Corner.y(), Corner.z(),
            Normal.x(), Normal.y(), Normal.z(),
            White, White, White, White,
            Uvs[I][0], Uvs[I][1],
        });
    }
    Indices.insert(Indices.end(), {Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
}

/** @brief 正二十面体 12 顶点(t = 黄金比例, 位于单位球面)。 */
constexpr float IcoT = 1.6180339887498948482f;
constexpr std::array<std::array<float, 3>, 12> IcoVertices {{
    {-1.0f, IcoT, 0.0f}, {1.0f, IcoT, 0.0f}, {-1.0f, -IcoT, 0.0f}, {1.0f, -IcoT, 0.0f},
    {0.0f, -1.0f, IcoT}, {0.0f, 1.0f, IcoT}, {0.0f, -1.0f, -IcoT}, {0.0f, 1.0f, -IcoT},
    {IcoT, 0.0f, -1.0f}, {IcoT, 0.0f, 1.0f}, {-IcoT, 0.0f, -1.0f}, {-IcoT, 0.0f, 1.0f},
}};

/** @brief 正二十面体 20 面(外法向 CCW 绕序的经典表)。 */
constexpr std::array<std::array<uint32_t, 3>, 20> IcoFaces {{
    {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11},
    {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
    {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9},
    {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1},
}};

} // namespace

PrimitiveMesh makeCube(float HalfExtent)
{
    // 评审修复(L12): 负半边长生成法线/绕序翻转的镜像几何(背面剔除下不可见);
    // Debug 断言暴露调用错误, Release 取绝对值兜底。
    assert(HalfExtent > 0.0f && "makeCube: 半边长必须为正");
    HalfExtent = std::abs(HalfExtent);

    PrimitiveMesh Result;
    Result.Vertices.reserve(24);
    Result.Indices.reserve(36);

    // 6 面: 法线 N 与面内轴 U/V 构成右手三元组(U × V = N)。
    pushFace(Result.Vertices, Result.Indices, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}, HalfExtent);   // +X
    pushFace(Result.Vertices, Result.Indices, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, HalfExtent);  // -X
    pushFace(Result.Vertices, Result.Indices, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, HalfExtent);  // +Y
    pushFace(Result.Vertices, Result.Indices, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, HalfExtent);  // -Y
    pushFace(Result.Vertices, Result.Indices, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, HalfExtent);   // +Z
    pushFace(Result.Vertices, Result.Indices, {0.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, HalfExtent); // -Z

    Result.computeBounds();
    return Result;
}

PrimitiveMesh makeUVSphere(uint32_t Sectors, uint32_t Rings, float Radius)
{
    // 评审修复(L12): 负半径生成内翻镜像球(剔除下不可见); Debug 断言暴露
    // 调用错误, Release 取绝对值兜底。
    assert(Radius > 0.0f && "makeUVSphere: 半径必须为正");
    Radius = std::abs(Radius);

    // 最少 3 经线 × 2 纬线, 否则退化。
    Sectors = std::max(Sectors, 3u);
    Rings = std::max(Rings, 2u);

    PrimitiveMesh Result;
    Result.Vertices.reserve(static_cast<size_t>(Sectors + 1) * (Rings + 1));
    Result.Indices.reserve(static_cast<size_t>(Sectors) * Rings * 6);

    // 顶点: Ring 0 = 北极(phi = 0)→ Ring R = 南极(phi = π); Sector 绕 Y 轴(theta 经度)。
    // 位置 = R·(sinφ·cosθ, cosφ, sinφ·sinθ); 法线 = 归一化位置(球面外向)。
    for (uint32_t Ring = 0; Ring <= Rings; ++Ring) {
        float const Phi = infra::Pi * static_cast<float>(Ring) / static_cast<float>(Rings);
        float const SinPhi = std::sin(Phi);
        float const CosPhi = std::cos(Phi);
        for (uint32_t Sector = 0; Sector <= Sectors; ++Sector) {
            float const Theta = infra::TwoPi * static_cast<float>(Sector) / static_cast<float>(Sectors);
            float const NX = SinPhi * std::cos(Theta);
            float const NY = CosPhi;
            float const NZ = SinPhi * std::sin(Theta);
            Result.Vertices.push_back(VertexPositionNormalColor {
                NX * Radius, NY * Radius, NZ * Radius,
                NX, NY, NZ,
                White, White, White, White,
                static_cast<float>(Sector) / static_cast<float>(Sectors),
                1.0f - static_cast<float>(Ring) / static_cast<float>(Rings),
            });
        }
    }

    // 索引: 每四边形 2 三角形 × 6 索引; (θ,φ)→(θ+dθ,φ)→(θ+dθ,φ+dφ) 绕序 CCW。
    uint32_t const Stride = Sectors + 1;
    for (uint32_t Ring = 0; Ring < Rings; ++Ring) {
        for (uint32_t Sector = 0; Sector < Sectors; ++Sector) {
            uint32_t const A = Ring * Stride + Sector;
            uint32_t const B = A + 1;
            uint32_t const C = B + Stride;
            uint32_t const D = A + Stride;
            Result.Indices.insert(Result.Indices.end(), {A, B, C, A, C, D});
        }
    }

    Result.computeBounds();
    return Result;
}

PrimitiveMesh makeIcosphere(uint32_t Subdivisions, float Radius)
{
    // 评审修复(L12): 负半径生成内翻镜像球(剔除下不可见); Debug 断言暴露
    // 调用错误, Release 取绝对值兜底。
    assert(Radius > 0.0f && "makeIcosphere: 半径必须为正");
    Radius = std::abs(Radius);

    // 基础网格: 12 顶点 / 20 面, 顶点先归一化到单位球再缩放到 Radius。
    std::vector<infra::Vec3f> Points;
    // 评审修复(L12): 原预留 12 + Subdivisions*60 低估 —— 细分 n 次的精确
    // 顶点数为 10·4^n + 2(每层新增边中点 30·4^k 个)。按精确公式预留; 对
    // n > 10 按 10·4^10+2 上限预留后按需增长(极大 n 的 4^n 属天文数字,
    // 避免移位回绕与天文数字预留)。
    uint32_t const ReserveSubdivisions = (std::min)(Subdivisions, 10u);
    Points.reserve(static_cast<size_t>(10) * (static_cast<size_t>(1) << (ReserveSubdivisions * 2u))
                   + 2u);
    for (std::array<float, 3> const& V : IcoVertices) {
        Points.push_back(infra::Vec3f {V[0], V[1], V[2]}.normalized() * Radius);
    }
    std::vector<std::array<uint32_t, 3>> Faces;
    Faces.reserve(20);
    for (std::array<uint32_t, 3> const& F : IcoFaces) {
        Faces.push_back(F);
    }

    // 细分: 每条边取中点并归一化回球面(按 (min,max) 边键缓存, 避免重复顶点),
    // 旧面 1 → 4: (a,ab,ca), (b,bc,ab), (c,ca,bc), (ab,bc,ca)。
    for (uint32_t S = 0; S < Subdivisions; ++S) {
        std::vector<std::array<uint32_t, 3>> NewFaces;
        NewFaces.reserve(Faces.size() * 4);
        std::unordered_map<uint64_t, uint32_t> MidpointCache;
        MidpointCache.reserve(Faces.size() * 2);
        auto Midpoint = [&](uint32_t A, uint32_t B) -> uint32_t {
            uint64_t const Key = (static_cast<uint64_t>(std::min(A, B)) << 32) | std::max(A, B);
            auto const [It, Inserted] = MidpointCache.try_emplace(Key, static_cast<uint32_t>(Points.size()));
            if (Inserted) {
                Points.push_back(((Points[A] + Points[B]) * 0.5f).normalized() * Radius);
            }
            return It->second;
        };
        for (std::array<uint32_t, 3> const& F : Faces) {
            uint32_t const AB = Midpoint(F[0], F[1]);
            uint32_t const BC = Midpoint(F[1], F[2]);
            uint32_t const CA = Midpoint(F[2], F[0]);
            NewFaces.push_back({F[0], AB, CA});
            NewFaces.push_back({F[1], BC, AB});
            NewFaces.push_back({F[2], CA, BC});
            NewFaces.push_back({AB, BC, CA});
        }
        Faces = std::move(NewFaces);
    }

    PrimitiveMesh Result;
    Result.Vertices.reserve(Points.size());
    Result.Indices.reserve(Faces.size() * 3);
    for (infra::Vec3f const& P : Points) {
        // P 已落在半径 Radius 球面上 → 法线 = P / Radius(单位化)。
        infra::Vec3f const N = (P / Radius).normalized();
        // v2: 球面 UV(经度/纬度映射; 主子午线接缝处允许重复, 图元级 UV 容差)。
        float const Longitude = std::atan2(N.z(), N.x());   // [-π, π]
        float const Latitude  = std::asin(std::clamp(N.y(), -1.0f, 1.0f));
        float const U = 0.5f + Longitude / infra::TwoPi;
        float const V = 0.5f - Latitude / infra::Pi;
        Result.Vertices.push_back(VertexPositionNormalColor {
            P.x(), P.y(), P.z(),
            N.x(), N.y(), N.z(),
            White, White, White, White,
            U, V,
        });
    }
    for (std::array<uint32_t, 3> const& F : Faces) {
        Result.Indices.insert(Result.Indices.end(), {F[0], F[1], F[2]});
    }

    Result.computeBounds();
    return Result;
}

PrimitiveMesh makePlane(float HalfExtent)
{
    // 评审修复(L12): 负半边长生成绕序翻转的镜像平面(背面剔除后不可见);
    // Debug 断言暴露调用错误, Release 取绝对值兜底。
    assert(HalfExtent > 0.0f && "makePlane: 半边长必须为正");
    HalfExtent = std::abs(HalfExtent);

    PrimitiveMesh Result;
    Result.Vertices.reserve(4);
    Result.Indices.reserve(6);

    // XZ 平面, 法线 +Y, 顶点色全白; 绕序使叉积 = +Y(从上方看 CCW)。
    float const H = HalfExtent;
    float const P[4][3] {
        {-H, 0.0f, H}, {H, 0.0f, H}, {H, 0.0f, -H}, {-H, 0.0f, -H},
    };
    for (float const (&C)[3] : P) {
        Result.Vertices.push_back(VertexPositionNormalColor {
            C[0], C[1], C[2],
            0.0f, 1.0f, 0.0f,
            White, White, White, White,
            (C[0] + H) / (2.0f * H), (C[2] + H) / (2.0f * H),
        });
    }
    Result.Indices = {0, 1, 2, 0, 2, 3};

    Result.computeBounds();
    return Result;
}

void PrimitiveMesh::computeBounds() noexcept
{
    if (Vertices.empty()) {
        Bounds = infra::AABB {};
        return;
    }
    infra::Vec3f Min {Vertices[0].PositionX, Vertices[0].PositionY, Vertices[0].PositionZ};
    infra::Vec3f Max = Min;
    for (VertexPositionNormalColor const& V : Vertices) {
        infra::Vec3f const P {V.PositionX, V.PositionY, V.PositionZ};
        Min = infra::componentMin(Min, P);
        Max = infra::componentMax(Max, P);
    }
    Bounds = infra::AABB(Min, Max);
}

} // namespace pictor::mirfak::scene
