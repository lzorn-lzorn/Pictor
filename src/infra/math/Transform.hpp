#pragma once

//
// Transform.hpp — TRS 复合变换(平移 · 旋转 · 缩放)
//
// 用途: 场景节点的标准变换表示。相比裸 Mat4f:
//   * 分量语义清晰, 插值(位置/旋转/缩放各自插值)自然;
//   * 逆变换走解析式(无矩阵求逆的数值误差), 仿射快速路径;
//   * 旋转用四元数, 天然支持 slerp/nlerp。
//

#include "Matrix.hpp"
#include "Quaternion.hpp"

namespace infra
{

struct Transform
{
    Vec3f Position {};                  // 平移
    Quaternion Rotation {};             // 旋转(单位四元数, 默认 identity)
    Vec3f Scale {1.0f, 1.0f, 1.0f};     // 缩放

    /**
     * @brief 合成矩阵: M = T * R * S(列向量约定, v' = M * v)
     */
    [[nodiscard]] Mat4f toMatrix() const noexcept
    {
        Mat3f const RotationMatrix = Rotation.toMatrix();
        Mat4f Result {};
        for (size_t Row = 0; Row < 3; ++Row) {
            for (size_t Column = 0; Column < 3; ++Column) {
                Result[Row][Column] = RotationMatrix[Row][Column] * Scale[Column];
            }
            Result[Row][3] = Position[Row];
        }
        Result[3][3] = 1.0f;
        return Result;
    }

    /**
     * @brief 逆变换矩阵(解析式: M^-1 = S^-1 * R^-1 * T^-1), 零奇异时按 identity 处理
     */
    [[nodiscard]] Mat4f toInverseMatrix() const noexcept
    {
        Mat3f const InverseRotation = Rotation.toMatrix().transpose();
        Vec3f const InverseScale {
            std::abs(Scale.x()) > Epsilon ? 1.0f / Scale.x() : 0.0f,
            std::abs(Scale.y()) > Epsilon ? 1.0f / Scale.y() : 0.0f,
            std::abs(Scale.z()) > Epsilon ? 1.0f / Scale.z() : 0.0f,
        };
        Mat4f Result {};
        for (size_t Row = 0; Row < 3; ++Row) {
            for (size_t Column = 0; Column < 3; ++Column) {
                Result[Row][Column] = InverseRotation[Row][Column] * InverseScale[Row];
            }
            Result[Row][3] = -(InverseRotation[Row][0] * Position.x()
                               + InverseRotation[Row][1] * Position.y()
                               + InverseRotation[Row][2] * Position.z()) * InverseScale[Row];
        }
        Result[3][3] = 1.0f;
        return Result;
    }

    /**
     * @brief 从矩阵分解(要求矩阵可分解为 TRS; 非均匀缩放 + 旋转亦可)
     * @note 缩放取自各列模长; 存在负行列式(镜像)时符号归入 X 轴缩放
     */
    static Transform fromMatrix(Mat4f const& Matrix4) noexcept
    {
        Transform Result;
        Mat3f RotationMatrix {};
        for (size_t Column = 0; Column < 3; ++Column) {
            Vec3f ColumnVector(Matrix4[0][Column], Matrix4[1][Column], Matrix4[2][Column]);
            Result.Scale[Column] = ColumnVector.length();
            if (Result.Scale[Column] > Epsilon) {
                RotationMatrix[0][Column] = ColumnVector.x() / Result.Scale[Column];
                RotationMatrix[1][Column] = ColumnVector.y() / Result.Scale[Column];
                RotationMatrix[2][Column] = ColumnVector.z() / Result.Scale[Column];
            }
            else {
                RotationMatrix[Column == 0 ? 0 : Column][Column] = 1.0f;
            }
        }
        if (RotationMatrix.determinant() < 0.0f) {
            Result.Scale[0] = -Result.Scale[0];
            for (size_t Row = 0; Row < 3; ++Row) {
                RotationMatrix[Row][0] = -RotationMatrix[Row][0];
            }
        }
        Result.Rotation = Quaternion::fromMatrix(RotationMatrix);
        Result.Position = Vec3f(Matrix4[0][3], Matrix4[1][3], Matrix4[2][3]);
        return Result;
    }

    /**
     * @brief 变换点(仿射, w=1)
     */
    [[nodiscard]] Vec3f transformPoint(Vec3f const& Point) const noexcept
    {
        return Rotation.rotate(Point * Scale) + Position;
    }

    /**
     * @brief 变换方向(w=0, 无平移)
     */
    [[nodiscard]] Vec3f transformDirection(Vec3f const& Direction) const noexcept
    {
        return Rotation.rotate(Direction * Scale);
    }

    /**
     * @brief 逆变换点
     */
    [[nodiscard]] Vec3f inverseTransformPoint(Vec3f const& Point) const noexcept
    {
        Vec3f const Scaled {
            std::abs(Scale.x()) > Epsilon ? 1.0f / Scale.x() : 0.0f,
            std::abs(Scale.y()) > Epsilon ? 1.0f / Scale.y() : 0.0f,
            std::abs(Scale.z()) > Epsilon ? 1.0f / Scale.z() : 0.0f,
        };
        return Rotation.conjugate().rotate(Point - Position) * Scaled;
    }

    /**
     * @brief 合成: 先应用 Other, 再应用 *this(世界变换 = Parent * Child)
     */
    [[nodiscard]] Transform operator*(Transform const& Other) const noexcept
    {
        Transform Result;
        Result.Rotation = Rotation * Other.Rotation;
        Result.Scale = Scale * Other.Scale;
        Result.Position = Rotation.rotate(Other.Position * Scale) + Position;
        return Result;
    }

    /**
     * @brief 逆变换
     */
    [[nodiscard]] Transform inverse() const noexcept
    {
        Transform Result;
        Result.Rotation = Rotation.conjugate();
        Result.Scale = Vec3f(
            std::abs(Scale.x()) > Epsilon ? 1.0f / Scale.x() : 0.0f,
            std::abs(Scale.y()) > Epsilon ? 1.0f / Scale.y() : 0.0f,
            std::abs(Scale.z()) > Epsilon ? 1.0f / Scale.z() : 0.0f);
        Result.Position = -(Result.Rotation.rotate(Position) * Result.Scale);
        return Result;
    }

    /**
     * @brief 插值: 位置/缩放线性插值, 旋转走最短弧 nlerp
     */
    [[nodiscard]] static Transform lerp(Transform const& A, Transform const& B, float T) noexcept
    {
        Transform Result;
        Result.Position = A.Position.lerp(B.Position, T);
        Result.Scale = A.Scale.lerp(B.Scale, T);
        Result.Rotation = Quaternion::nlerp(A.Rotation, B.Rotation, T);
        return Result;
    }
};

} // namespace infra
