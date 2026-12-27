// ============================================================================
// MeshCook.hpp — 纯确定性网格烹饪算法(焊接/法线/切线/QEM 简化/凸包)
// ============================================================================
//
// [定位]
//   网格烹饪管线的几何算法层。全部为纯确定性函数: 相同输入恒产出相同
//   输出, 无静态可变状态, 无随机数, 任意线程可并发调用。输入含 NaN/Inf
//   或越界索引的三角形一律跳过(除注明外), 不抛异常、不崩溃。
//
// [通用约定]
//   * 索引为三角形列表: 只处理前 IndexCount/3 个完整三角形, 忽略尾部余数;
//   * 所有算法输出为新的 CookedMeshData, 输入不被修改;
//   * 平局一律按顶点/面索引升序裁决, 保证逐位确定性。

#pragma once
#include <infra/asset/cookmesh/CookedMeshData.hpp>
#include <infra/common/Export.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::cookmesh {

/**
 * @brief 焊接重复顶点: 空间哈希网格(cell = max(2*Epsilon, 1e-4)), 位置距离
 *        ≤ Epsilon 且法线/UV 完全相等(逐位)的顶点合并到最先出现的代表,
 *        索引重映射, 孤立顶点移除。
 * @param Mesh 源网格; 越界索引丢弃
 * @param WeldEpsilon 焊接距离(取绝对值)
 */
[[nodiscard]] PICTOR_CORE_API CookedMeshData doWeld(
    CookedMeshData const& Mesh, float WeldEpsilon);

/**
 * @brief 逐顶点法线: 每三角形叉积法线累加(AngleWeighted = true 时按顶点
 *        处夹角加权, 否则面积加权), 归一化输出; 退化三角形跳过。
 * @param Mesh 源网格; 位置/UV 保持不变, 切线保持原值(如需一致请随后调
 *        doGenerateTangents)
 * @param AngleWeighted 是否按角加权
 */
[[nodiscard]] PICTOR_CORE_API CookedMeshData doGenerateNormals(
    CookedMeshData const& Mesh, bool AngleWeighted);

/**
 * @brief 逐顶点切线: 标准 (P, UV) 切线帧, 按三角形累加后相对法线正交化
 *        并归一化; UV 退化(行列式 ≈ 0)的三角形跳过(该顶点切线保持零)。
 * @param Mesh 源网格; 位置/法线/UV 保持不变
 */
[[nodiscard]] PICTOR_CORE_API CookedMeshData doGenerateTangents(
    CookedMeshData const& Mesh);

/**
 * @brief QEM 边坍缩简化: 每顶点二次型 = 面平面二次型之和(按初始几何计算),
 *        迭代取最小代价坍缩(cost = v'Qv', v' 为 3x3 最优解, 奇异时回退到
 *        两端点误差小者), 每次坍缩后贪心重算, 平局按顶点索引对升序;
 *        坍缩产生的重复索引三角形即时移除。验证: 输出无重复索引三角形、
 *        索引全在界内、三角形数 ≤ 输入。
 * @param Mesh 源网格
 * @param TargetTriangleRatio 目标三角形比(0, 1], 钳制到该区间; 已达标则原样返回)
 * @note 属性(法线/UV/切线)跟随存活顶点, 不重插值; 不施加拓扑/边界约束,
 *       可能出现三角形翻转(网格简化的常见取舍)。
 */
[[nodiscard]] PICTOR_CORE_API CookedMeshData doSimplify(
    CookedMeshData const& Mesh, float TargetTriangleRatio);

/**
 * @brief LOD 链: 每层由上一层按对应比例简化(第 0 层 = 输入经 Ratios[0] 简化)。
 * @param Mesh 源网格
 * @param Ratios 严格递减且 ∈ (0, 1]; 不满足时返回空链
 */
[[nodiscard]] PICTOR_CORE_API std::vector<CookedMeshData> buildLodChain(
    CookedMeshData const& Mesh, std::span<float const> Ratios);

/**
 * @brief 3D QuickHull 凸包: 去重(ε=1e-5)后求最小凸多面体, 输出外法向
 *        三角形(顶点法线/切线/UV 置零)。
 * @param Points 输入点集
 * @return 凸包网格; 去重后不足 4 个不共面点(重合/共线/共面)时返回错误
 */
[[nodiscard]] PICTOR_CORE_API std::expected<CookedMeshData, std::string>
computeConvexHull(std::vector<std::array<float, 3>> const& Points);

} // namespace infra::cookmesh
