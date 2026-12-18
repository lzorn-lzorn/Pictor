// MathBenchmark.cpp — 数学库性能基准: 向量/矩阵/四元数/颜色转换热点。
//
// 场景(每类基本操作的 ns/op):
//   vec4.add / vec4.dot / vec4.normalize          4 宽向量运算
//   mat4.multiply / mat4.vec4                      4x4 矩阵(走 SIMD 快速路径)
//   quat.rotate                                     四元数旋转向量(快速叉积路径)
//   color.srgbDecode / color.srgbEncodeFast / color.byteExact / color.byteFast
//                                                   颜色转换(查找表/多项式/pow)
// 基线: 无(自对比; 环境信息含 SIMD 后端名称, 便于跨配置对比)

#include "benchmark/BenchmarkCommon.hpp"

#include <infra/math/Color.hpp>
#include <infra/math/Matrix.hpp>
#include <infra/math/Quaternion.hpp>
#include <infra/math/Vector.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace pictor::infra;

namespace
{
    constexpr std::size_t Batch = 4096; // 每次计时调用内的基本操作数

    // 输入数据(每次调用重复使用, 防编译器整体优化)
    std::vector<Vec4f> VecA;
    std::vector<Vec4f> VecB;
    std::vector<Mat4f> MatA;
    std::vector<Mat4f> MatB;
    std::vector<Quaternion> Quats;
    std::vector<Vec3f> Points;
    std::vector<LinearColor3D> LinearColors;

    void ensureData()
    {
        if (!VecA.empty()) {
            return;
        }
        VecA.resize(Batch);
        VecB.resize(Batch);
        MatA.resize(Batch);
        MatB.resize(Batch);
        Quats.resize(Batch);
        Points.resize(Batch);
        LinearColors.resize(Batch);
        for (std::size_t I = 0; I < Batch; ++I) {
            float const F = static_cast<float>(I);
            VecA[I] = Vec4f(F * 0.001f, F * 0.002f, F * 0.003f, F * 0.004f);
            VecB[I] = Vec4f(F * 0.005f, F * 0.004f, F * 0.003f, F * 0.002f);
            MatA[I] = Mat4f::translation(Vec3f(F * 0.001f, 0.0f, 0.0f))
                    * Mat4f::rotationZ(F * 0.0001f);
            MatB[I] = Mat4f::rotationY(F * 0.0002f)
                    * Mat4f::translation(Vec3f(0.0f, F * 0.001f, 0.0f));
            Quats[I] = Quaternion::fromAxisAngle(
                Vec3f(1.0f, 2.0f, 3.0f).normalized(), F * 0.0007f);
            Points[I] = Vec3f(F * 0.001f, F * 0.002f, -F * 0.003f);
            LinearColors[I] = LinearColor3D(F * 0.0002f, F * 0.0001f, 0.5f);
        }
    }
}

// ---------------------------------------------------------------------------
// 向量
// ---------------------------------------------------------------------------

static void BenchVec4Add()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        Vec4f const Sum = VecA[I] + VecB[I];
        Accumulator += Sum.x() + Sum.w();
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchVec4Dot()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        Accumulator += VecA[I].dot(VecB[I]);
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchVec4Normalize()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        Vec4f const N = (VecA[I] + Vec4f(1.0f)).normalized();
        Accumulator += N.x();
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchVec4NormalizeFast()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        Vec4f const N = (VecA[I] + Vec4f(1.0f)).normalizedFast();
        Accumulator += N.x();
    }
    Bm::doNotOptimize(Accumulator);
}

// ---------------------------------------------------------------------------
// 矩阵
// ---------------------------------------------------------------------------

static void BenchMat4Multiply()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        Mat4f const Product = MatA[I] * MatB[I];
        Accumulator += Product[0][0] + Product[3][3];
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchMat4TransformVec4()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        Vec4f const Transformed = MatA[I] * Vec4f(Points[I].x(), Points[I].y(), Points[I].z(), 1.0f);
        Accumulator += Transformed.x() + Transformed.w();
    }
    Bm::doNotOptimize(Accumulator);
}

// ---------------------------------------------------------------------------
// 四元数
// ---------------------------------------------------------------------------

static void BenchQuaternionRotate()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        Vec3f const Rotated = Quats[I].rotate(Points[I]);
        Accumulator += Rotated.x() + Rotated.z();
    }
    Bm::doNotOptimize(Accumulator);
}

// ---------------------------------------------------------------------------
// 颜色转换
// ---------------------------------------------------------------------------

static void BenchColorSrgbDecodeLut()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        // 8-bit 解码走查找表路径(经 fromByteSrgb)
        Color3D const Bytes(LinearColors[I]);
        LinearColor3D const Decoded = Bytes.toLinear();
        Accumulator += Decoded.r();
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchColorSrgbDecodePow()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        // 精确 pow 解码路径
        SrgbColor3D const Encoded(LinearColors[I].clamp(0.0f, 1.0f));
        LinearColor3D const Decoded = Encoded.toLinear();
        Accumulator += Decoded.r();
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchColorSrgbEncodeFast()
{
    ensureData();
    float Accumulator = 0.0f;
    for (std::size_t I = 0; I < Batch; ++I) {
        SrgbColor3D const Encoded = LinearColors[I].clamp(0.0f, 1.0f).toSrgbFast();
        Accumulator += Encoded.r();
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchColorSrgbByteExact()
{
    ensureData();
    int Accumulator = 0;
    for (std::size_t I = 0; I < Batch; ++I) {
        Color3D const Bytes(LinearColors[I]); // 精确 pow + 量化
        Accumulator += Bytes.R;
    }
    Bm::doNotOptimize(Accumulator);
}

static void BenchColorSrgbByteFast()
{
    ensureData();
    int Accumulator = 0;
    for (std::size_t I = 0; I < Batch; ++I) {
        Color3D const Bytes = Color3D::fromLinearFast(LinearColors[I]); // 多项式 + 量化
        Accumulator += Bytes.R;
    }
    Bm::doNotOptimize(Accumulator);
}

PICTOR_BENCHMARK("math", "vec4", "add", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "Vec4f 加法", BenchVec4Add);
PICTOR_BENCHMARK("math", "vec4", "dot", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "Vec4f 点积", BenchVec4Dot);
PICTOR_BENCHMARK("math", "vec4", "normalize", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "Vec4f 精确归一化(sqrt+乘倒数)", BenchVec4Normalize);
PICTOR_BENCHMARK("math", "vec4", "normalizeFast", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "Vec4f 快速归一化(rsqrt 近似)", BenchVec4NormalizeFast);
PICTOR_BENCHMARK("math", "mat4", "multiply", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "Mat4f 乘法(SIMD 快速路径)", BenchMat4Multiply);
PICTOR_BENCHMARK("math", "mat4", "vec4", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "Mat4f * Vec4f(SIMD 快速路径)", BenchMat4TransformVec4);
PICTOR_BENCHMARK("math", "quat", "rotate", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "四元数旋转向量(快速叉积路径)", BenchQuaternionRotate);
PICTOR_BENCHMARK("math", "color", "srgbDecodeLut", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "8-bit sRGB 解码(查找表)", BenchColorSrgbDecodeLut);
PICTOR_BENCHMARK("math", "color", "srgbDecodePow", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "sRGB 解码(std::pow 精确)", BenchColorSrgbDecodePow);
PICTOR_BENCHMARK("math", "color", "srgbEncodeFast", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "sRGB 编码(多项式快速)", BenchColorSrgbEncodeFast);
PICTOR_BENCHMARK("math", "color", "srgbByteExact", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "线性->8-bit(std::pow 精确)", BenchColorSrgbByteExact);
PICTOR_BENCHMARK("math", "color", "srgbByteFast", "4k", Batch, PictorBench::EMeasureMode::Bulk, "", "线性->8-bit(多项式快速)", BenchColorSrgbByteFast);
