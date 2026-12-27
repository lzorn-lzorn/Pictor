// ============================================================================
// MeshCook.cpp — 纯确定性网格烹饪算法实现
// ============================================================================
//
// 实现要点:
//   * doWeld: 空间哈希网格(cell = max(2ε, 1e-4)), 27 邻域按固定顺序扫描,
//     候选按插入序(原顶点索引升序) → 合并到最先出现的代表;
//   * doGenerateNormals: 叉积法线累加(角加权 = 单位法线 × 顶点处夹角,
//     否则面积加权叉积), 逐顶点归一化;
//   * doGenerateTangents: Lengyel 切线帧, 按三角形累加后对法线正交化;
//   * doSimplify: QEM 边坍缩。二次型按初始几何累加, 每轮全量重算候选代价
//     (v'Qv', v' = 3x3 最优解, 奇异回退端点), 平局按 (A,B) 索引对升序;
//     坍缩即移除共享边的退化面, 结束压实 + 全量校验;
//   * computeConvexHull: 3D QuickHull。去重(ε=1e-5) → 最远点初始四面体
//     → 逐轮取全局最远外部点(平局取低面号), 边邻接 BFS 收集可见面, 地平线
//     补面并用质心(严格内点)定外向, 输出前最终外向校验。

#include <infra/asset/cookmesh/MeshCook.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace infra::cookmesh {

namespace {

using Vec3 = infra::Vec3f;

[[nodiscard]] Vec3 positionOf(CookedVertex const& Vertex) noexcept
{
    return Vec3{Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ};
}

[[nodiscard]] Vec3 normalOf(CookedVertex const& Vertex) noexcept
{
    return Vec3{Vertex.NormalX, Vertex.NormalY, Vertex.NormalZ};
}

void writePosition(CookedVertex& Vertex, Vec3 const& Position) noexcept
{
    Vertex.PositionX = Position.x();
    Vertex.PositionY = Position.y();
    Vertex.PositionZ = Position.z();
}

void writeNormal(CookedVertex& Vertex, Vec3 const& Normal) noexcept
{
    Vertex.NormalX = Normal.x();
    Vertex.NormalY = Normal.y();
    Vertex.NormalZ = Normal.z();
}

// ========================= QEM 二次型 =========================

/** @brief 对称 4x4 平面二次型(double 累加, 布局 [00 01 02 03 | 11 12 13 | 22 23 | 33])。 */
struct PlaneQuadric {
    double Values[10]{};

    void addPlane(double A, double B, double C, double D) noexcept
    {
        Values[0] += A * A;
        Values[1] += A * B;
        Values[2] += A * C;
        Values[3] += A * D;
        Values[4] += B * B;
        Values[5] += B * C;
        Values[6] += B * D;
        Values[7] += C * C;
        Values[8] += C * D;
        Values[9] += D * D;
    }

    void addQuadric(PlaneQuadric const& Other) noexcept
    {
        for (uint32_t Index = 0; Index < 10; ++Index) {
            Values[Index] += Other.Values[Index];
        }
    }

    /** @brief v'Qv 误差(v = (X, Y, Z, 1))。 */
    [[nodiscard]] double evaluate(double X, double Y, double Z) const noexcept
    {
        return X * (Values[0] * X + 2.0 * (Values[1] * Y + Values[2] * Z + Values[3]))
             + Y * (Values[4] * Y + 2.0 * (Values[5] * Z + Values[6]))
             + Z * (Values[7] * Z + 2.0 * Values[8])
             + Values[9];
    }

    /**
     * @brief 最优位置: 解 3x3 对称系统(Cramer); 奇异或非有限时回退到两端点
     *        中误差小者。OutCost 恒写入所选位置的代价。
     */
    [[nodiscard]] Vec3 optimalPosition(Vec3 const& EndpointA, Vec3 const& EndpointB,
                                       double& OutCost) const noexcept
    {
        double const A11 = Values[0], A12 = Values[1], A13 = Values[2];
        double const A22 = Values[4], A23 = Values[5], A33 = Values[7];
        double const B1 = -Values[3], B2 = -Values[6], B3 = -Values[8];
        double const Det = A11 * (A22 * A33 - A23 * A23)
                         - A12 * (A12 * A33 - A23 * A13)
                         + A13 * (A12 * A23 - A22 * A13);
        constexpr double SingularThreshold = 1e-12;
        if (std::abs(Det) > SingularThreshold) {
            double const InvDet = 1.0 / Det;
            double const X = (B1 * (A22 * A33 - A23 * A23)
                              - A12 * (B2 * A33 - B3 * A23)
                              + A13 * (B2 * A23 - B3 * A22)) * InvDet;
            double const Y = (A11 * (B2 * A33 - B3 * A23)
                              - B1 * (A12 * A33 - A13 * A23)
                              + A13 * (A12 * B3 - A13 * B2)) * InvDet;
            double const Z = (A11 * (A22 * B3 - A23 * B2)
                              - A12 * (A12 * B3 - A13 * B2)
                              + B1 * (A12 * A23 - A13 * A22)) * InvDet;
            OutCost = evaluate(X, Y, Z);
            if (std::isfinite(X) && std::isfinite(Y) && std::isfinite(Z)
                && std::isfinite(OutCost)) {
                return Vec3{static_cast<float>(X), static_cast<float>(Y), static_cast<float>(Z)};
            }
        }
        double const CostA = evaluate(EndpointA.x(), EndpointA.y(), EndpointA.z());
        double const CostB = evaluate(EndpointB.x(), EndpointB.y(), EndpointB.z());
        if (CostA <= CostB) {
            OutCost = CostA;
            return EndpointA;
        }
        OutCost = CostB;
        return EndpointB;
    }
};

// ========================= QuickHull 面 =========================

struct HullFace {
    std::array<uint32_t, 3> Vertices{};
    Vec3 Normal{};
    float D{0.0f};
    bool Removed{false};
};

/** @brief 去重后的点集 AABB(空集返回零盒)。 */
[[nodiscard]] infra::AABB computePointsBounds(std::vector<Vec3> const& Points) noexcept
{
    if (Points.empty()) {
        return infra::AABB{};
    }
    infra::AABB Result{Points[0], Points[0]};
    for (Vec3 const& Point : Points) {
        Result = Result.expanded(Point);
    }
    return Result;
}

} // namespace

// ========================= 焊接 =========================

CookedMeshData doWeld(CookedMeshData const& Mesh, float WeldEpsilon)
{
    size_t const VertexCount = Mesh.Vertices.size();
    if (VertexCount == 0) {
        return CookedMeshData{};
    }
    float const Eps = (std::max)(std::abs(WeldEpsilon), 0.0f);
    float const CellSize = (std::max)(2.0f * Eps, 1e-4f);

    auto CellOf = [CellSize](float Value) {
        double const Scaled = std::floor(static_cast<double>(Value) / CellSize);
        constexpr double Int64Max = 9223372036854775807.0;
        return static_cast<int64_t>(std::clamp(Scaled, -Int64Max, Int64Max));
    };
    auto CellKey = [](int64_t X, int64_t Y, int64_t Z) {
        uint64_t Hash = static_cast<uint64_t>(X) * 0x9E3779B97F4A7C15ull;
        Hash ^= static_cast<uint64_t>(Y) * 0xC2B2AE3D27D4EB4Full;
        Hash ^= static_cast<uint64_t>(Z) * 0x27D4EB2F165667C5ull;
        return Hash;
    };

    std::unordered_map<uint64_t, std::vector<uint32_t>> Grid;
    std::vector<uint32_t> Representative(VertexCount, UINT32_MAX);
    for (uint32_t Index = 0; Index < VertexCount; ++Index) {
        CookedVertex const& Vertex = Mesh.Vertices[Index];
        int64_t const CellX = CellOf(Vertex.PositionX);
        int64_t const CellY = CellOf(Vertex.PositionY);
        int64_t const CellZ = CellOf(Vertex.PositionZ);
        uint32_t MergeTarget = UINT32_MAX;
        for (int64_t Dz = -1; Dz <= 1 && MergeTarget == UINT32_MAX; ++Dz) {
            for (int64_t Dy = -1; Dy <= 1 && MergeTarget == UINT32_MAX; ++Dy) {
                for (int64_t Dx = -1; Dx <= 1 && MergeTarget == UINT32_MAX; ++Dx) {
                    auto const It = Grid.find(CellKey(CellX + Dx, CellY + Dy, CellZ + Dz));
                    if (It == Grid.end()) {
                        continue;
                    }
                    for (uint32_t const Candidate : It->second) {
                        CookedVertex const& Other = Mesh.Vertices[Candidate];
                        float const DX = Vertex.PositionX - Other.PositionX;
                        float const DY = Vertex.PositionY - Other.PositionY;
                        float const DZ = Vertex.PositionZ - Other.PositionZ;
                        if (DX * DX + DY * DY + DZ * DZ > Eps * Eps) {
                            continue;
                        }
                        if (Vertex.NormalX != Other.NormalX || Vertex.NormalY != Other.NormalY
                            || Vertex.NormalZ != Other.NormalZ) {
                            continue;
                        }
                        if (Vertex.U != Other.U || Vertex.V != Other.V) {
                            continue;
                        }
                        MergeTarget = Candidate;
                        break;
                    }
                }
            }
        }
        if (MergeTarget == UINT32_MAX) {
            Representative[Index] = Index;
            Grid[CellKey(CellX, CellY, CellZ)].push_back(Index);
        }
        else {
            Representative[Index] = MergeTarget;
        }
    }

    // 压实: 代表按首次出现顺序, 孤立顶点自然移除
    std::vector<uint32_t> Remap(VertexCount, UINT32_MAX);
    CookedMeshData Result;
    Result.Vertices.reserve(VertexCount);
    for (uint32_t Index = 0; Index < VertexCount; ++Index) {
        uint32_t const Rep = Representative[Index];
        if (Remap[Rep] == UINT32_MAX) {
            Remap[Rep] = static_cast<uint32_t>(Result.Vertices.size());
            Result.Vertices.push_back(Mesh.Vertices[Rep]);
        }
        Remap[Index] = Remap[Rep];
    }
    Result.Indices.reserve(Mesh.Indices.size());
    for (uint32_t const Index : Mesh.Indices) {
        if (Index < VertexCount) {
            Result.Indices.push_back(Remap[Index]);
        }
    }
    return Result;
}

// ========================= 法线 =========================

CookedMeshData doGenerateNormals(CookedMeshData const& Mesh, bool AngleWeighted)
{
    CookedMeshData Result = Mesh;
    size_t const VertexCount = Result.Vertices.size();
    std::vector<Vec3> Accumulator(VertexCount, Vec3{0.0f, 0.0f, 0.0f});
    size_t const FaceCount = Result.Indices.size() / 3;
    for (size_t Face = 0; Face < FaceCount; ++Face) {
        uint32_t const I0 = Result.Indices[Face * 3 + 0];
        uint32_t const I1 = Result.Indices[Face * 3 + 1];
        uint32_t const I2 = Result.Indices[Face * 3 + 2];
        if (I0 >= VertexCount || I1 >= VertexCount || I2 >= VertexCount) {
            continue;
        }
        Vec3 const P0 = positionOf(Result.Vertices[I0]);
        Vec3 const P1 = positionOf(Result.Vertices[I1]);
        Vec3 const P2 = positionOf(Result.Vertices[I2]);
        Vec3 const Cross = Vec3::cross(P1 - P0, P2 - P0);
        if (Cross.lengthSquared() <= infra::EpsilonSquared) {
            continue; // 退化三角形
        }
        if (AngleWeighted) {
            Vec3 const Unit = Cross.normalized();
            auto CornerAngle = [](Vec3 const& A, Vec3 const& B, Vec3 const& C) {
                Vec3 const AB = (B - A).normalized();
                Vec3 const AC = (C - A).normalized();
                return std::acos(std::clamp(AB.dot(AC), -1.0f, 1.0f));
            };
            Accumulator[I0] += Unit * CornerAngle(P0, P1, P2);
            Accumulator[I1] += Unit * CornerAngle(P1, P2, P0);
            Accumulator[I2] += Unit * CornerAngle(P2, P0, P1);
        }
        else {
            Accumulator[I0] += Cross; // 面积加权
            Accumulator[I1] += Cross;
            Accumulator[I2] += Cross;
        }
    }
    for (uint32_t Index = 0; Index < VertexCount; ++Index) {
        writeNormal(Result.Vertices[Index], Accumulator[Index].normalized());
    }
    return Result;
}

// ========================= 切线 =========================

CookedMeshData doGenerateTangents(CookedMeshData const& Mesh)
{
    CookedMeshData Result = Mesh;
    size_t const VertexCount = Result.Vertices.size();
    std::vector<Vec3> Accumulator(VertexCount, Vec3{0.0f, 0.0f, 0.0f});
    size_t const FaceCount = Result.Indices.size() / 3;
    for (size_t Face = 0; Face < FaceCount; ++Face) {
        uint32_t const I0 = Result.Indices[Face * 3 + 0];
        uint32_t const I1 = Result.Indices[Face * 3 + 1];
        uint32_t const I2 = Result.Indices[Face * 3 + 2];
        if (I0 >= VertexCount || I1 >= VertexCount || I2 >= VertexCount) {
            continue;
        }
        CookedVertex const& V0 = Result.Vertices[I0];
        CookedVertex const& V1 = Result.Vertices[I1];
        CookedVertex const& V2 = Result.Vertices[I2];
        Vec3 const E1 = positionOf(V1) - positionOf(V0);
        Vec3 const E2 = positionOf(V2) - positionOf(V0);
        float const DU1 = V1.U - V0.U;
        float const DU2 = V2.U - V0.U;
        float const DV1 = V1.V - V0.V;
        float const DV2 = V2.V - V0.V;
        float const Det = DU1 * DV2 - DU2 * DV1;
        if (std::abs(Det) <= 1e-12f) {
            continue; // 退化 UV
        }
        float const R = 1.0f / Det;
        Vec3 const Tangent = (E1 * DV2 - E2 * DV1) * R;
        Accumulator[I0] += Tangent;
        Accumulator[I1] += Tangent;
        Accumulator[I2] += Tangent;
    }
    for (uint32_t Index = 0; Index < VertexCount; ++Index) {
        Vec3 const Normal = normalOf(Result.Vertices[Index]);
        Vec3 const Tangent =
            (Accumulator[Index] - Normal * Normal.dot(Accumulator[Index])).normalized();
        Result.Vertices[Index].TangentX = Tangent.x();
        Result.Vertices[Index].TangentY = Tangent.y();
        Result.Vertices[Index].TangentZ = Tangent.z();
    }
    return Result;
}

// ========================= QEM 简化 =========================

CookedMeshData doSimplify(CookedMeshData const& Mesh, float TargetTriangleRatio)
{
    size_t const VertexCount = Mesh.Vertices.size();
    size_t const FaceCount = Mesh.Indices.size() / 3;
    if (VertexCount == 0 || FaceCount == 0) {
        return Mesh;
    }
    double const Ratio =
        std::clamp(static_cast<double>(TargetTriangleRatio), 0.0, 1.0);
    size_t const TargetFaces = (std::max)(
        size_t{1},
        static_cast<size_t>(std::llround(static_cast<double>(FaceCount) * Ratio)));
    if (TargetFaces >= FaceCount) {
        return Mesh; // 已达标
    }

    std::vector<Vec3> Positions(VertexCount);
    for (uint32_t Index = 0; Index < VertexCount; ++Index) {
        Positions[Index] = positionOf(Mesh.Vertices[Index]);
    }
    std::vector<CookedVertex> Attributes = Mesh.Vertices;
    std::vector<PlaneQuadric> Quadrics(VertexCount);
    std::vector<bool> Alive(VertexCount, true);
    std::vector<uint32_t> Faces(Mesh.Indices.begin(), Mesh.Indices.end());
    std::vector<uint8_t> FaceAlive(FaceCount, 1);

    // 面平面二次型(按初始几何一次性累加)
    for (size_t Face = 0; Face < FaceCount; ++Face) {
        uint32_t const I0 = Faces[Face * 3 + 0];
        uint32_t const I1 = Faces[Face * 3 + 1];
        uint32_t const I2 = Faces[Face * 3 + 2];
        if (I0 >= VertexCount || I1 >= VertexCount || I2 >= VertexCount) {
            FaceAlive[Face] = 0;
            continue;
        }
        Vec3 Normal = Vec3::cross(Positions[I1] - Positions[I0],
                                  Positions[I2] - Positions[I0]);
        if (Normal.lengthSquared() <= infra::EpsilonSquared) {
            FaceAlive[Face] = 0;
            continue;
        }
        Normal = Normal.normalized();
        double const D = -static_cast<double>(Normal.dot(Positions[I0]));
        PlaneQuadric FaceQuadric;
        FaceQuadric.addPlane(Normal.x(), Normal.y(), Normal.z(), D);
        Quadrics[I0].addQuadric(FaceQuadric);
        Quadrics[I1].addQuadric(FaceQuadric);
        Quadrics[I2].addQuadric(FaceQuadric);
    }
    size_t LiveFaces = 0;
    for (uint8_t const AliveFlag : FaceAlive) {
        LiveFaces += AliveFlag != 0 ? 1u : 0u;
    }

    constexpr double MaxCost = 1e30;
    size_t const MaxIterations = VertexCount * 2 + 16;
    for (size_t Iteration = 0; Iteration < MaxIterations && LiveFaces > TargetFaces; ++Iteration) {
        struct Candidate {
            double Cost;
            uint32_t A;
            uint32_t B;
            Vec3 Position; ///< v' = argmin v'Qv'(坍缩后直接采用)
        };
        std::vector<Candidate> Candidates;
        Candidates.reserve(LiveFaces * 3);
        std::unordered_set<uint64_t> SeenEdges;
        SeenEdges.reserve(LiveFaces * 3);
        for (size_t Face = 0; Face < FaceCount; ++Face) {
            if (FaceAlive[Face] == 0) {
                continue;
            }
            uint32_t const V0 = Faces[Face * 3 + 0];
            uint32_t const V1 = Faces[Face * 3 + 1];
            uint32_t const V2 = Faces[Face * 3 + 2];
            uint32_t const Edges[3][2] = {{V0, V1}, {V1, V2}, {V2, V0}};
            for (auto const& Edge : Edges) {
                uint32_t const A = (std::min)(Edge[0], Edge[1]);
                uint32_t const B = (std::max)(Edge[0], Edge[1]);
                uint64_t const Key = (static_cast<uint64_t>(A) << 32) | B;
                if (!SeenEdges.insert(Key).second) {
                    continue;
                }
                PlaneQuadric Combined = Quadrics[A];
                Combined.addQuadric(Quadrics[B]);
                double Cost = 0.0;
                Vec3 const Optimal =
                    Combined.optimalPosition(Positions[A], Positions[B], Cost);
                if (!(Cost < MaxCost)) {
                    continue;
                }
                Candidates.push_back(Candidate{Cost, A, B, Optimal});
            }
        }
        if (Candidates.empty()) {
            break;
        }
        // 确定性最小: (cost, A, B) 字典序
        size_t Best = 0;
        for (size_t Index = 1; Index < Candidates.size(); ++Index) {
            Candidate const& Current = Candidates[Index];
            Candidate const& BestSoFar = Candidates[Best];
            if (Current.Cost < BestSoFar.Cost
                || (Current.Cost == BestSoFar.Cost
                    && (Current.A < BestSoFar.A
                        || (Current.A == BestSoFar.A && Current.B < BestSoFar.B)))) {
                Best = Index;
            }
        }
        uint32_t const Survivor = Candidates[Best].A;
        uint32_t const Victim = Candidates[Best].B;

        // 应用坍缩: 二次型合并, 位置取候选期最优解, 属性跟随存活顶点
        PlaneQuadric Combined = Quadrics[Survivor];
        Combined.addQuadric(Quadrics[Victim]);
        Vec3 const NewPosition = Candidates[Best].Position;
        Positions[Survivor] = NewPosition;
        writePosition(Attributes[Survivor], NewPosition);
        Quadrics[Survivor] = Combined;
        Alive[Victim] = false;

        for (size_t Face = 0; Face < FaceCount; ++Face) {
            if (FaceAlive[Face] == 0) {
                continue;
            }
            uint32_t* Corner = &Faces[Face * 3];
            bool Touches = false;
            for (uint32_t Slot = 0; Slot < 3; ++Slot) {
                if (Corner[Slot] == Victim) {
                    Corner[Slot] = Survivor;
                    Touches = true;
                }
            }
            if (!Touches) {
                continue;
            }
            if (Corner[0] == Corner[1] || Corner[1] == Corner[2] || Corner[0] == Corner[2]) {
                FaceAlive[Face] = 0;
                --LiveFaces;
            }
        }
    }

    // 压实输出(存活顶点重映射; 防御性丢弃重复索引面)
    std::vector<uint32_t> Remap(VertexCount, UINT32_MAX);
    CookedMeshData Result;
    Result.Vertices.reserve(VertexCount);
    for (uint32_t Index = 0; Index < VertexCount; ++Index) {
        if (!Alive[Index]) {
            continue;
        }
        Remap[Index] = static_cast<uint32_t>(Result.Vertices.size());
        CookedVertex Vertex = Attributes[Index];
        writePosition(Vertex, Positions[Index]);
        Result.Vertices.push_back(Vertex);
    }
    Result.Indices.reserve(LiveFaces * 3);
    for (size_t Face = 0; Face < FaceCount; ++Face) {
        if (FaceAlive[Face] == 0) {
            continue;
        }
        uint32_t const R0 = Remap[Faces[Face * 3 + 0]];
        uint32_t const R1 = Remap[Faces[Face * 3 + 1]];
        uint32_t const R2 = Remap[Faces[Face * 3 + 2]];
        if (R0 == UINT32_MAX || R1 == UINT32_MAX || R2 == UINT32_MAX) {
            continue;
        }
        if (R0 == R1 || R1 == R2 || R0 == R2) {
            continue;
        }
        Result.Indices.push_back(R0);
        Result.Indices.push_back(R1);
        Result.Indices.push_back(R2);
    }
    return Result;
}

// ========================= LOD 链 =========================

std::vector<CookedMeshData> buildLodChain(CookedMeshData const& Mesh,
                                          std::span<float const> Ratios)
{
    std::vector<CookedMeshData> Chain;
    float Previous = std::numeric_limits<float>::infinity();
    for (float const Ratio : Ratios) {
        if (!(Ratio > 0.0f && Ratio <= 1.0f && Ratio < Previous)) {
            return {}; // 必须严格递减且 ∈ (0, 1]
        }
        Previous = Ratio;
    }
    Chain.reserve(Ratios.size());
    CookedMeshData Current = Mesh;
    for (float const Ratio : Ratios) {
        Current = doSimplify(Current, Ratio);
        Chain.push_back(Current);
    }
    return Chain;
}

// ========================= 凸包(QuickHull) =========================

std::expected<CookedMeshData, std::string> computeConvexHull(
    std::vector<std::array<float, 3>> const& Points)
{
    if (Points.empty()) {
        return std::unexpected("cookmesh: convexHull: no input points");
    }

    // 1) 去重(ε=1e-5): 字典序排序后与已保留点全量比较; 非有限点丢弃
    std::vector<Vec3> HullPoints;
    HullPoints.reserve(Points.size());
    {
        std::vector<size_t> Order;
        Order.reserve(Points.size());
        for (size_t Index = 0; Index < Points.size(); ++Index) {
            if (std::isfinite(Points[Index][0]) && std::isfinite(Points[Index][1])
                && std::isfinite(Points[Index][2])) {
                Order.push_back(Index);
            }
        }
        std::sort(Order.begin(), Order.end(), [&Points](size_t A, size_t B) {
            for (uint32_t Axis = 0; Axis < 3; ++Axis) {
                if (Points[A][Axis] != Points[B][Axis]) {
                    return Points[A][Axis] < Points[B][Axis];
                }
            }
            return false;
        });
        constexpr float DedupeEpsilon = 1e-5f;
        constexpr float DedupeEpsilonSquared = DedupeEpsilon * DedupeEpsilon;
        for (size_t const Index : Order) {
            bool Duplicate = false;
            for (Vec3 const& Kept : HullPoints) {
                float const DX = Points[Index][0] - Kept.x();
                float const DY = Points[Index][1] - Kept.y();
                float const DZ = Points[Index][2] - Kept.z();
                if (DX * DX + DY * DY + DZ * DZ <= DedupeEpsilonSquared) {
                    Duplicate = true;
                    break;
                }
            }
            if (!Duplicate) {
                HullPoints.push_back(Vec3{Points[Index][0], Points[Index][1], Points[Index][2]});
            }
        }
    }
    size_t const PointCount = HullPoints.size();
    if (PointCount < 4) {
        return std::unexpected("cookmesh: convexHull: need at least 4 distinct points");
    }

    // 2) 初始四面体(最远点法, 平局取低索引)
    size_t I0 = 0;
    size_t I1 = 0;
    {
        float BestDistanceSquared = -1.0f;
        for (size_t Index = 1; Index < PointCount; ++Index) {
            float const DistanceSquared = HullPoints[Index].distanceSquared(HullPoints[I0]);
            if (DistanceSquared > BestDistanceSquared) {
                BestDistanceSquared = DistanceSquared;
                I1 = Index;
            }
        }
        if (BestDistanceSquared <= 1e-10f) {
            return std::unexpected("cookmesh: convexHull: degenerate input (all points coincident)");
        }
    }
    size_t I2 = 0;
    {
        Vec3 const LineDirection = HullPoints[I1] - HullPoints[I0];
        float const LineLengthSquared = LineDirection.lengthSquared();
        float BestDistanceSquared = -1.0f;
        for (size_t Index = 0; Index < PointCount; ++Index) {
            Vec3 const Offset = HullPoints[Index] - HullPoints[I0];
            float const DistanceSquared =
                Vec3::cross(Offset, LineDirection).lengthSquared() / LineLengthSquared;
            if (DistanceSquared > BestDistanceSquared) {
                BestDistanceSquared = DistanceSquared;
                I2 = Index;
            }
        }
        if (BestDistanceSquared <= 1e-12f) {
            return std::unexpected("cookmesh: convexHull: degenerate input (points collinear)");
        }
    }
    size_t I3 = 0;
    {
        Vec3 const PlaneNormal =
            Vec3::cross(HullPoints[I1] - HullPoints[I0], HullPoints[I2] - HullPoints[I0]).normalized();
        float BestDistance = -1.0f;
        for (size_t Index = 0; Index < PointCount; ++Index) {
            float const Distance =
                std::abs((HullPoints[Index] - HullPoints[I0]).dot(PlaneNormal));
            if (Distance > BestDistance) {
                BestDistance = Distance;
                I3 = Index;
            }
        }
        infra::AABB const Box = computePointsBounds(HullPoints);
        float const Scale = (std::max)(
            (std::max)(Box.Max.x() - Box.Min.x(),
                       (std::max)(Box.Max.y() - Box.Min.y(), Box.Max.z() - Box.Min.z())),
            1e-3f);
        if (BestDistance <= 1e-9f * Scale) {
            return std::unexpected("cookmesh: convexHull: degenerate input (points coplanar)");
        }
    }

    // 3) 质心(去重后点集的严格内点, 用于定外向)
    Vec3 Centroid{0.0f, 0.0f, 0.0f};
    for (Vec3 const& Point : HullPoints) {
        Centroid += Point;
    }
    Centroid /= static_cast<float>(PointCount);

    // 4) 初始四面体 4 面(外向绕序)
    std::vector<HullFace> Faces;
    Faces.reserve(PointCount * 2);
    auto AddFace = [&HullPoints, &Faces](uint32_t A, uint32_t B, uint32_t C, uint32_t Inside) {
        Vec3 const PA = HullPoints[A];
        Vec3 const PB = HullPoints[B];
        Vec3 const PC = HullPoints[C];
        Vec3 Normal = Vec3::cross(PB - PA, PC - PA);
        if (Normal.dot(HullPoints[Inside] - PA) > 0.0f) {
            std::swap(B, C);
            Normal = Vec3::cross(PB - PA, PC - PA);
        }
        Vec3 const Unit = Normal.normalized();
        Faces.push_back(HullFace{{A, B, C}, Unit, -Unit.dot(PA), false});
    };
    AddFace(static_cast<uint32_t>(I0), static_cast<uint32_t>(I1),
            static_cast<uint32_t>(I2), static_cast<uint32_t>(I3));
    AddFace(static_cast<uint32_t>(I0), static_cast<uint32_t>(I2),
            static_cast<uint32_t>(I3), static_cast<uint32_t>(I1));
    AddFace(static_cast<uint32_t>(I0), static_cast<uint32_t>(I3),
            static_cast<uint32_t>(I1), static_cast<uint32_t>(I2));
    AddFace(static_cast<uint32_t>(I1), static_cast<uint32_t>(I3),
            static_cast<uint32_t>(I2), static_cast<uint32_t>(I0));

    // 5) 迭代扩张
    infra::AABB const Box = computePointsBounds(HullPoints);
    float const Scale = (std::max)(
        (std::max)(Box.Max.x() - Box.Min.x(),
                   (std::max)(Box.Max.y() - Box.Min.y(), Box.Max.z() - Box.Min.z())),
        1e-3f);
    float const VisibilityTolerance = 1e-9f * Scale;
    size_t const MaxIterations = PointCount + 8;
    for (size_t Iteration = 0; Iteration < MaxIterations; ++Iteration) {
        // 全局最远外部点(平局: 先扫到者 = 低面号/低点号)
        size_t BestFace = SIZE_MAX;
        size_t BestPoint = SIZE_MAX;
        float BestDistance = 0.0f;
        for (size_t FaceIndex = 0; FaceIndex < Faces.size(); ++FaceIndex) {
            HullFace const& Face = Faces[FaceIndex];
            if (Face.Removed) {
                continue;
            }
            for (size_t PointIndex = 0; PointIndex < PointCount; ++PointIndex) {
                float const Distance = Face.Normal.dot(HullPoints[PointIndex]) + Face.D;
                if (Distance > VisibilityTolerance && Distance > BestDistance) {
                    BestDistance = Distance;
                    BestFace = FaceIndex;
                    BestPoint = PointIndex;
                }
            }
        }
        if (BestFace == SIZE_MAX) {
            break; // 所有点都在凸包内/上
        }

        // 边 → 存活面表(确定性: 面索引升序插入)
        std::unordered_map<uint64_t, std::vector<size_t>> EdgeFaces;
        for (size_t FaceIndex = 0; FaceIndex < Faces.size(); ++FaceIndex) {
            HullFace const& Face = Faces[FaceIndex];
            if (Face.Removed) {
                continue;
            }
            for (uint32_t Edge = 0; Edge < 3; ++Edge) {
                uint32_t A = Face.Vertices[Edge];
                uint32_t B = Face.Vertices[(Edge + 1) % 3];
                if (A > B) {
                    std::swap(A, B);
                }
                EdgeFaces[(static_cast<uint64_t>(A) << 32) | B].push_back(FaceIndex);
            }
        }
        // 可见面 BFS(可见区域在凸包上连通)
        std::vector<uint8_t> Visible(Faces.size(), 0);
        std::vector<size_t> Queue{BestFace};
        Visible[BestFace] = 1;
        for (size_t Cursor = 0; Cursor < Queue.size(); ++Cursor) {
            size_t const FaceIndex = Queue[Cursor];
            HullFace const& Face = Faces[FaceIndex];
            for (uint32_t Edge = 0; Edge < 3; ++Edge) {
                uint32_t A = Face.Vertices[Edge];
                uint32_t B = Face.Vertices[(Edge + 1) % 3];
                if (A > B) {
                    std::swap(A, B);
                }
                for (size_t const Neighbor :
                     EdgeFaces[(static_cast<uint64_t>(A) << 32) | B]) {
                    if (Neighbor == FaceIndex || Visible[Neighbor] != 0) {
                        continue;
                    }
                    HullFace const& Other = Faces[Neighbor];
                    float const Distance =
                        Other.Normal.dot(HullPoints[BestPoint]) + Other.D;
                    if (Distance > VisibilityTolerance) {
                        Visible[Neighbor] = 1;
                        Queue.push_back(Neighbor);
                    }
                }
            }
        }
        // 地平线边: 恰属于一个可见面的边(按该可见面绕序取方向)
        std::vector<std::pair<uint32_t, uint32_t>> Horizon;
        for (size_t const FaceIndex : Queue) {
            HullFace const& Face = Faces[FaceIndex];
            for (uint32_t Edge = 0; Edge < 3; ++Edge) {
                uint32_t A = Face.Vertices[Edge];
                uint32_t B = Face.Vertices[(Edge + 1) % 3];
                uint32_t const Lo = (std::min)(A, B);
                uint32_t const Hi = (std::max)(A, B);
                size_t VisibleCount = 0;
                for (size_t const Other :
                     EdgeFaces[(static_cast<uint64_t>(Lo) << 32) | Hi]) {
                    if (Visible[Other] != 0) {
                        ++VisibleCount;
                    }
                }
                if (VisibleCount == 1) {
                    Horizon.emplace_back(A, B);
                }
            }
        }
        // 移除可见面, 沿地平线补面(以质心定外向)
        for (size_t const FaceIndex : Queue) {
            Faces[FaceIndex].Removed = true;
        }
        for (auto const& [A, B] : Horizon) {
            uint32_t U = A;
            uint32_t V = B;
            Vec3 const PU = HullPoints[U];
            Vec3 const PV = HullPoints[V];
            Vec3 const PP = HullPoints[BestPoint];
            Vec3 Normal = Vec3::cross(PV - PU, PP - PU);
            // 外向判据: 质心(严格内点)必须在面法线负侧; 否则翻转绕序
            if (Normal.dot(Centroid - PU) > 0.0f) {
                std::swap(U, V);
                Normal *= -1.0f;
            }
            if (Normal.lengthSquared() <= 1e-14f) {
                continue; // 近退化边, 跳过
            }
            Vec3 const Unit = Normal.normalized();
            Faces.push_back(HullFace{
                {U, V, static_cast<uint32_t>(BestPoint)}, Unit, -Unit.dot(PU), false});
        }
    }

    // 6) 压实输出 + 最终外向校验
    std::vector<uint32_t> Remap(PointCount, UINT32_MAX);
    CookedMeshData Out;
    for (HullFace const& Face : Faces) {
        if (Face.Removed) {
            continue;
        }
        uint32_t Mapped[3]{};
        for (uint32_t Slot = 0; Slot < 3; ++Slot) {
            uint32_t const VertexIndex = Face.Vertices[Slot];
            if (Remap[VertexIndex] == UINT32_MAX) {
                Remap[VertexIndex] = static_cast<uint32_t>(Out.Vertices.size());
                Vec3 const& Position = HullPoints[VertexIndex];
                Out.Vertices.push_back(CookedVertex{
                    Position.x(), Position.y(), Position.z(),
                    0.0f, 0.0f, 0.0f,
                    0.0f, 0.0f, 0.0f,
                    0.0f, 0.0f});
            }
            Mapped[Slot] = Remap[VertexIndex];
        }
        Vec3 const A = positionOf(Out.Vertices[Mapped[0]]);
        Vec3 const B = positionOf(Out.Vertices[Mapped[1]]);
        Vec3 const C = positionOf(Out.Vertices[Mapped[2]]);
        Vec3 const FaceNormal = Vec3::cross(B - A, C - A);
        if (FaceNormal.lengthSquared() <= 1e-14f) {
            continue; // 退化面丢弃
        }
        if (FaceNormal.dot(Centroid - A) > 0.0f) {
            std::swap(Mapped[1], Mapped[2]); // 最终外向保证: 质心必须在负侧
        }
        Out.Indices.push_back(Mapped[0]);
        Out.Indices.push_back(Mapped[1]);
        Out.Indices.push_back(Mapped[2]);
    }
    if (Out.Indices.empty()) {
        return std::unexpected("cookmesh: convexHull: failed to produce a hull");
    }
    return Out;
}

} // namespace infra::cookmesh
