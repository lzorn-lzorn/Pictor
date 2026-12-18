#pragma once

//
// Simd.hpp — 显式 SIMD 快速路径(4 宽 float 向量与 4x4 矩阵)
//
// 策略: 标量 constexpr 实现(Matrix.hpp)仍是唯一"参考语义", SIMD 路径仅用于
// float Mat4x4 运行时运算, 由 Matrix::multiply 在运行时经 simd::Enabled 分派;
// 常量求值(std::is_constant_evaluated)与标量平台自动回落到标量循环。
//
// 平台覆盖:
//   x86-64      SSE2 基线 + 可选 AVX2/FMA(由 PICTOR_SIMD 编译选项注入 -mavx2 -mfma)
//   arm64       NEON 基线(无需额外编译选项)
//   其它        标量回退
//
// 确定性: SIMD 路径的 + - * 与标量逐位一致; FMA 收缩仅在启用 FMA 的平台
// 影响末位 ULP(与标量 a*b+c 相比), 见 MathCommon.hpp 的确定性契约。
//

#include <cmath>
#include <cstddef>

#if defined(__SSE2__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(_M_X64)
#  define PICTO_SIMD_SSE 1
#  include <emmintrin.h>
#  include <xmmintrin.h>
#  if defined(__FMA__)
#    include <immintrin.h>
#  endif
#elif defined(__aarch64__) || defined(__ARM_NEON)
#  define PICTO_SIMD_NEON 1
#  include <arm_neon.h>
#endif

namespace infra::simd
{

/**
 * @brief 当前构建是否启用 SIMD 快速路径
 */
inline constexpr bool Enabled =
#if defined(PICTO_SIMD_SSE) || defined(PICTO_SIMD_NEON)
    true;
#else
    false;
#endif

/**
 * @brief 当前 SIMD 后端名称(基准/日志报告用)
 */
inline constexpr char const* Name =
#if defined(PICTO_SIMD_SSE)
#  if defined(__FMA__)
    "SSE2/AVX/FMA";
#  elif defined(__AVX2__)
    "SSE2/AVX2";
#  else
    "SSE2";
#  endif
#elif defined(PICTO_SIMD_NEON)
    "NEON";
#else
    "scalar";
#endif

// ===========================================================================
// SimdF4 — 16 字节对齐的 4 宽 float 向量
// ===========================================================================

#if defined(PICTO_SIMD_SSE)

struct alignas(16) SimdF4
{
    __m128 Value;

    SimdF4() noexcept = default;
    explicit SimdF4(float Scalar) noexcept : Value(_mm_set1_ps(Scalar)) {}
    SimdF4(float X, float Y, float Z, float W) noexcept : Value(_mm_set_ps(W, Z, Y, X)) {}
    explicit SimdF4(float const* Ptr) noexcept : Value(_mm_load_ps(Ptr)) {}
    explicit SimdF4(__m128 In) noexcept : Value(In) {}

    void store(float* Ptr) const noexcept { _mm_store_ps(Ptr, Value); }

    [[nodiscard]] float x() const noexcept { return _mm_cvtss_f32(Value); }
    [[nodiscard]] float y() const noexcept { return _mm_cvtss_f32(_mm_shuffle_ps(Value, Value, _MM_SHUFFLE(1, 1, 1, 1))); }
    [[nodiscard]] float z() const noexcept { return _mm_cvtss_f32(_mm_shuffle_ps(Value, Value, _MM_SHUFFLE(2, 2, 2, 2))); }
    [[nodiscard]] float w() const noexcept { return _mm_cvtss_f32(_mm_shuffle_ps(Value, Value, _MM_SHUFFLE(3, 3, 3, 3))); }

    friend SimdF4 operator+(SimdF4 L, SimdF4 R) noexcept { return SimdF4(_mm_add_ps(L.Value, R.Value)); }
    friend SimdF4 operator-(SimdF4 L, SimdF4 R) noexcept { return SimdF4(_mm_sub_ps(L.Value, R.Value)); }
    friend SimdF4 operator*(SimdF4 L, SimdF4 R) noexcept { return SimdF4(_mm_mul_ps(L.Value, R.Value)); }
    friend SimdF4 operator/(SimdF4 L, SimdF4 R) noexcept { return SimdF4(_mm_div_ps(L.Value, R.Value)); }
    friend SimdF4 min(SimdF4 L, SimdF4 R) noexcept { return SimdF4(_mm_min_ps(L.Value, R.Value)); }
    friend SimdF4 max(SimdF4 L, SimdF4 R) noexcept { return SimdF4(_mm_max_ps(L.Value, R.Value)); }
    friend SimdF4 sqrt(SimdF4 V) noexcept { return SimdF4(_mm_sqrt_ps(V.Value)); }
    friend SimdF4 rsqrt(SimdF4 V) noexcept { return SimdF4(_mm_rsqrt_ps(V.Value)); }

    /** @brief A*B + C(FMA 平台收缩为单指令) */
    friend SimdF4 mulAdd(SimdF4 A, SimdF4 B, SimdF4 C) noexcept
    {
#if defined(__FMA__)
        return SimdF4(_mm_fmadd_ps(A.Value, B.Value, C.Value));
#else
        return SimdF4(_mm_add_ps(_mm_mul_ps(A.Value, B.Value), C.Value));
#endif
    }

    /** @brief 四分量点积 */
    friend float dot(SimdF4 A, SimdF4 B) noexcept
    {
        __m128 const M = _mm_mul_ps(A.Value, B.Value);
        __m128 const Hi = _mm_movehl_ps(M, M);
        __m128 const Sum = _mm_add_ps(M, Hi);
        __m128 const Shuf = _mm_shuffle_ps(Sum, Sum, _MM_SHUFFLE(1, 1, 1, 1));
        return _mm_cvtss_f32(_mm_add_ss(Sum, Shuf));
    }
};

#elif defined(PICTO_SIMD_NEON)

struct alignas(16) SimdF4
{
    float32x4_t Value;

    SimdF4() noexcept = default;
    explicit SimdF4(float Scalar) noexcept : Value(vdupq_n_f32(Scalar)) {}
    SimdF4(float X, float Y, float Z, float W) noexcept
    {
        float Buffer[4] = {X, Y, Z, W};
        Value = vld1q_f32(Buffer);
    }
    explicit SimdF4(float const* Ptr) noexcept : Value(vld1q_f32(Ptr)) {}
    explicit SimdF4(float32x4_t In) noexcept : Value(In) {}

    void store(float* Ptr) const noexcept { vst1q_f32(Ptr, Value); }

    [[nodiscard]] float x() const noexcept { return vgetq_lane_f32(Value, 0); }
    [[nodiscard]] float y() const noexcept { return vgetq_lane_f32(Value, 1); }
    [[nodiscard]] float z() const noexcept { return vgetq_lane_f32(Value, 2); }
    [[nodiscard]] float w() const noexcept { return vgetq_lane_f32(Value, 3); }

    friend SimdF4 operator+(SimdF4 L, SimdF4 R) noexcept { return SimdF4(vaddq_f32(L.Value, R.Value)); }
    friend SimdF4 operator-(SimdF4 L, SimdF4 R) noexcept { return SimdF4(vsubq_f32(L.Value, R.Value)); }
    friend SimdF4 operator*(SimdF4 L, SimdF4 R) noexcept { return SimdF4(vmulq_f32(L.Value, R.Value)); }
    friend SimdF4 operator/(SimdF4 L, SimdF4 R) noexcept
    {
        // NEON 无除法指令: 倒数估计 + 2 次牛顿迭代(相对误差 ~1e-6)
        float32x4_t const Rec = vrecpeq_f32(R.Value);
        float32x4_t Step = vrecpsq_f32(R.Value, Rec);
        float32x4_t Refined = vmulq_f32(Rec, Step);
        Step = vrecpsq_f32(R.Value, Refined);
        Refined = vmulq_f32(Refined, Step);
        return SimdF4(vmulq_f32(L.Value, Refined));
    }
    friend SimdF4 min(SimdF4 L, SimdF4 R) noexcept { return SimdF4(vminq_f32(L.Value, R.Value)); }
    friend SimdF4 max(SimdF4 L, SimdF4 R) noexcept { return SimdF4(vmaxq_f32(L.Value, R.Value)); }
    friend SimdF4 sqrt(SimdF4 V) noexcept
    {
        // 平方根倒数估计 + 牛顿: y = 0.5*y*(3 - x*y*y)
        float32x4_t const Rec = vrsqrteq_f32(V.Value);
        float32x4_t Y = vmulq_f32(Rec, vrsqrtsq_f32(vmulq_f32(V.Value, Rec), Rec));
        Y = vmulq_f32(Y, vrsqrtsq_f32(vmulq_f32(V.Value, Y), Y));
        return SimdF4(vmulq_f32(V.Value, Y));
    }
    friend SimdF4 rsqrt(SimdF4 V) noexcept
    {
        float32x4_t const Rec = vrsqrteq_f32(V.Value);
        float32x4_t Y = vmulq_f32(Rec, vrsqrtsq_f32(vmulq_f32(V.Value, Rec), Rec));
        return SimdF4(vmulq_f32(Y, vrsqrtsq_f32(vmulq_f32(V.Value, Y), Y)));
    }

    /** @brief A*B + C(NEON 原生 FMA) */
    friend SimdF4 mulAdd(SimdF4 A, SimdF4 B, SimdF4 C) noexcept
    {
        return SimdF4(vfmaq_f32(C.Value, A.Value, B.Value));
    }

    /** @brief 四分量点积 */
    friend float dot(SimdF4 A, SimdF4 B) noexcept
    {
        return vaddvq_f32(vmulq_f32(A.Value, B.Value));
    }
};

#else // 标量回退

struct alignas(16) SimdF4
{
    float Data[4] {};

    SimdF4() noexcept = default;
    explicit SimdF4(float Scalar) noexcept : Data {Scalar, Scalar, Scalar, Scalar} {}
    SimdF4(float X, float Y, float Z, float W) noexcept : Data {X, Y, Z, W} {}
    explicit SimdF4(float const* Ptr) noexcept : Data {Ptr[0], Ptr[1], Ptr[2], Ptr[3]} {}

    void store(float* Ptr) const noexcept
    {
        Ptr[0] = Data[0];
        Ptr[1] = Data[1];
        Ptr[2] = Data[2];
        Ptr[3] = Data[3];
    }

    [[nodiscard]] float x() const noexcept { return Data[0]; }
    [[nodiscard]] float y() const noexcept { return Data[1]; }
    [[nodiscard]] float z() const noexcept { return Data[2]; }
    [[nodiscard]] float w() const noexcept { return Data[3]; }

    friend SimdF4 operator+(SimdF4 L, SimdF4 R) noexcept
    {
        return SimdF4(L.Data[0] + R.Data[0], L.Data[1] + R.Data[1], L.Data[2] + R.Data[2], L.Data[3] + R.Data[3]);
    }
    friend SimdF4 operator-(SimdF4 L, SimdF4 R) noexcept
    {
        return SimdF4(L.Data[0] - R.Data[0], L.Data[1] - R.Data[1], L.Data[2] - R.Data[2], L.Data[3] - R.Data[3]);
    }
    friend SimdF4 operator*(SimdF4 L, SimdF4 R) noexcept
    {
        return SimdF4(L.Data[0] * R.Data[0], L.Data[1] * R.Data[1], L.Data[2] * R.Data[2], L.Data[3] * R.Data[3]);
    }
    friend SimdF4 operator/(SimdF4 L, SimdF4 R) noexcept
    {
        return SimdF4(L.Data[0] / R.Data[0], L.Data[1] / R.Data[1], L.Data[2] / R.Data[2], L.Data[3] / R.Data[3]);
    }
    friend SimdF4 min(SimdF4 L, SimdF4 R) noexcept
    {
        return SimdF4(
            L.Data[0] < R.Data[0] ? L.Data[0] : R.Data[0],
            L.Data[1] < R.Data[1] ? L.Data[1] : R.Data[1],
            L.Data[2] < R.Data[2] ? L.Data[2] : R.Data[2],
            L.Data[3] < R.Data[3] ? L.Data[3] : R.Data[3]);
    }
    friend SimdF4 max(SimdF4 L, SimdF4 R) noexcept
    {
        return SimdF4(
            L.Data[0] > R.Data[0] ? L.Data[0] : R.Data[0],
            L.Data[1] > R.Data[1] ? L.Data[1] : R.Data[1],
            L.Data[2] > R.Data[2] ? L.Data[2] : R.Data[2],
            L.Data[3] > R.Data[3] ? L.Data[3] : R.Data[3]);
    }
    friend SimdF4 sqrt(SimdF4 V) noexcept
    {
        return SimdF4(std::sqrt(V.Data[0]), std::sqrt(V.Data[1]), std::sqrt(V.Data[2]), std::sqrt(V.Data[3]));
    }
    friend SimdF4 rsqrt(SimdF4 V) noexcept
    {
        return SimdF4(1.0f / std::sqrt(V.Data[0]), 1.0f / std::sqrt(V.Data[1]),
                      1.0f / std::sqrt(V.Data[2]), 1.0f / std::sqrt(V.Data[3]));
    }
    friend SimdF4 mulAdd(SimdF4 A, SimdF4 B, SimdF4 C) noexcept
    {
        return SimdF4(A.Data[0] * B.Data[0] + C.Data[0], A.Data[1] * B.Data[1] + C.Data[1],
                      A.Data[2] * B.Data[2] + C.Data[2], A.Data[3] * B.Data[3] + C.Data[3]);
    }
    friend float dot(SimdF4 A, SimdF4 B) noexcept
    {
        return A.Data[0] * B.Data[0] + A.Data[1] * B.Data[1] + A.Data[2] * B.Data[2] + A.Data[3] * B.Data[3];
    }
};

#endif

// ===========================================================================
// Mat4x4 快速路径(行优先存储, 与 Matrix<float,4>::Elements 布局一致)
// ===========================================================================

#if defined(PICTO_SIMD_SSE)

/** @brief Out[i][j] = sum_k A[i][k] * B[k][j]; 指针均须 16 字节对齐 */
inline void multiplyMat4(float const* A, float const* B, float* Out) noexcept
{
    __m128 const B0 = _mm_load_ps(B + 0);
    __m128 const B1 = _mm_load_ps(B + 4);
    __m128 const B2 = _mm_load_ps(B + 8);
    __m128 const B3 = _mm_load_ps(B + 12);
    for (int Row = 0; Row < 4; ++Row) {
        __m128 const A_ = _mm_load_ps(A + Row * 4);
        __m128 R = _mm_mul_ps(_mm_shuffle_ps(A_, A_, _MM_SHUFFLE(0, 0, 0, 0)), B0);
        R = _mm_add_ps(R, _mm_mul_ps(_mm_shuffle_ps(A_, A_, _MM_SHUFFLE(1, 1, 1, 1)), B1));
        R = _mm_add_ps(R, _mm_mul_ps(_mm_shuffle_ps(A_, A_, _MM_SHUFFLE(2, 2, 2, 2)), B2));
        R = _mm_add_ps(R, _mm_mul_ps(_mm_shuffle_ps(A_, A_, _MM_SHUFFLE(3, 3, 3, 3)), B3));
        _mm_store_ps(Out + Row * 4, R);
    }
}

/** @brief Out[i] = sum_k M[i][k] * V[k] */
inline void multiplyMat4Vec4(float const* M, float const* V, float* Out) noexcept
{
    __m128 const V_ = _mm_load_ps(V);
    for (int Row = 0; Row < 4; ++Row) {
        __m128 const Row_ = _mm_load_ps(M + Row * 4);
        __m128 const Product = _mm_mul_ps(Row_, V_);
        // 水平求和: (p0+p1) + (p2+p3)
        __m128 const Hi = _mm_movehl_ps(Product, Product);
        __m128 const Sum = _mm_add_ps(Product, Hi);
        __m128 const Shuf = _mm_shuffle_ps(Sum, Sum, _MM_SHUFFLE(1, 1, 1, 1));
        Out[Row] = _mm_cvtss_f32(_mm_add_ss(Sum, Shuf));
    }
}

/** @brief 4x4 转置 */
inline void transposeMat4(float const* In, float* Out) noexcept
{
    __m128 R0 = _mm_load_ps(In + 0);
    __m128 R1 = _mm_load_ps(In + 4);
    __m128 R2 = _mm_load_ps(In + 8);
    __m128 R3 = _mm_load_ps(In + 12);
    _MM_TRANSPOSE4_PS(R0, R1, R2, R3);
    _mm_store_ps(Out + 0, R0);
    _mm_store_ps(Out + 4, R1);
    _mm_store_ps(Out + 8, R2);
    _mm_store_ps(Out + 12, R3);
}

#elif defined(PICTO_SIMD_NEON)

/** @brief Out[i][j] = sum_k A[i][k] * B[k][j]; 指针均须 16 字节对齐 */
inline void multiplyMat4(float const* A, float const* B, float* Out) noexcept
{
    float32x4_t const B0 = vld1q_f32(B + 0);
    float32x4_t const B1 = vld1q_f32(B + 4);
    float32x4_t const B2 = vld1q_f32(B + 8);
    float32x4_t const B3 = vld1q_f32(B + 12);
    for (int Row = 0; Row < 4; ++Row) {
        float32x4_t const A_ = vld1q_f32(A + Row * 4);
        float32x4_t R = vmulq_laneq_f32(B0, A_, 0);
        R = vfmaq_laneq_f32(R, B1, A_, 1);
        R = vfmaq_laneq_f32(R, B2, A_, 2);
        R = vfmaq_laneq_f32(R, B3, A_, 3);
        vst1q_f32(Out + Row * 4, R);
    }
}

/** @brief Out[i] = sum_k M[i][k] * V[k] */
inline void multiplyMat4Vec4(float const* M, float const* V, float* Out) noexcept
{
    float32x4_t const V_ = vld1q_f32(V);
    for (int Row = 0; Row < 4; ++Row) {
        float32x4_t const Row_ = vld1q_f32(M + Row * 4);
        Out[Row] = vaddvq_f32(vmulq_f32(Row_, V_));
    }
}

/** @brief 4x4 转置 */
inline void transposeMat4(float const* In, float* Out) noexcept
{
    float32x4x4_t const Rows = vld4q_f32(In);
    vst1q_f32(Out + 0, Rows.val[0]);
    vst1q_f32(Out + 4, Rows.val[1]);
    vst1q_f32(Out + 8, Rows.val[2]);
    vst1q_f32(Out + 12, Rows.val[3]);
}

#else

inline void multiplyMat4(float const* A, float const* B, float* Out) noexcept
{
    for (int Row = 0; Row < 4; ++Row) {
        for (int Column = 0; Column < 4; ++Column) {
            float Sum = 0.0f;
            for (int K = 0; K < 4; ++K) {
                Sum += A[Row * 4 + K] * B[K * 4 + Column];
            }
            Out[Row * 4 + Column] = Sum;
        }
    }
}

inline void multiplyMat4Vec4(float const* M, float const* V, float* Out) noexcept
{
    for (int Row = 0; Row < 4; ++Row) {
        Out[Row] = M[Row * 4 + 0] * V[0] + M[Row * 4 + 1] * V[1]
                 + M[Row * 4 + 2] * V[2] + M[Row * 4 + 3] * V[3];
    }
}

inline void transposeMat4(float const* In, float* Out) noexcept
{
    for (int Row = 0; Row < 4; ++Row) {
        for (int Column = 0; Column < 4; ++Column) {
            Out[Column * 4 + Row] = In[Row * 4 + Column];
        }
    }
}

#endif

} // namespace infra::simd
