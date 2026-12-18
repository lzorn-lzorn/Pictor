#ifndef PICTOR_BASIC_HPP
#define PICTOR_BASIC_HPP

#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <new>

#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__))
#  include <immintrin.h> // _mm_pause
#elif defined(__aarch64__) || defined(__arm__)
#  include <arm_acle.h> // __yield
#endif

namespace infra{

[[nodiscard]] constexpr bool isPowerOfTwo(size_t Value) noexcept {
    return (Value != 0 && (Value & (Value - 1)) == 0);
}

/**
 * @brief 向上对齐到 Alignment 的倍数.
 * @pre 前置条件(契约, 调用方保证):
 *       ① Alignment 非零且为 2 的幂;
 *       ② Value + Alignment - 1 不得回绕(加法可表示).
 *      不满足时行为未定义; debug 构建以断言在非 constexpr 路径拦截 ①/②.
 */
[[nodiscard]] constexpr size_t alignup(size_t Value, size_t Alignment) noexcept {
    if (!std::is_constant_evaluated()) {
        assert(isPowerOfTwo(Alignment));
        assert(Value <= SIZE_MAX - (Alignment - 1));
    }
    return (Value + Alignment - 1) & ~(Alignment - 1);
}

/**
 * @brief 向下对齐到 Alignment 的倍数.
 * @pre Alignment 非零且为 2 的幂(debug 构建断言拦截).
 */
[[nodiscard]] constexpr size_t aligndown(size_t Value, size_t Alignment) noexcept {
    if (!std::is_constant_evaluated()) {
        assert(isPowerOfTwo(Alignment));
    }
    return Value & ~(Alignment - 1);
}

/**
 * @brief 向上取整到最近的 2 的幂.
 * @return >= Value 的最小 2 的幂; Value <= 1 时返回 1.
 */
[[nodiscard]] constexpr size_t roundUpToPowerOfTwo(size_t Value) noexcept {
    if (Value <= 1) {
        return 1;
    }
    return size_t{1} << std::bit_width(Value - 1);
}

// ---- 大小单位(二进制倍数) ----

inline constexpr size_t Kibibyte = 1024ULL;            ///< 1 KiB
inline constexpr size_t Mebibyte = 1024ULL * 1024;     ///< 1 MiB
inline constexpr size_t Gibibyte = 1024ULL * 1024 * 1024;  ///< 1 GiB

#ifdef __cpp_lib_hardware_interference_size
inline constexpr size_t CacheLineSize = std::hardware_destructive_interference_size;
#else
inline constexpr size_t CacheLineSize = 64;
#endif

inline void relax() noexcept {
#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__))
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __yield();
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

#if defined(_MSC_VER)
#   define FORCE_INLINE __forceinline
#   define INTERFACE __declspec(novtable)
#else
#   define FORCE_INLINE inline __attribute__((always_inline))
#   define INTERFACE
#endif

// 分支预测提示(热路径 if 使用, 不影响语义)
#if defined(__GNUC__) || defined(__clang__)
#   define LIKELY(x)   __builtin_expect(!!(x), 1)
#   define UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#   define LIKELY(x)   (x)
#   define UNLIKELY(x) (x)
#endif


#ifndef NDEBUG
#   ifdef _MSC_VER
#       include <intrin.h>
#       define BREAKPOINT() __debugbreak()
#   elif defined(__clang__) || defined(__GNUC__)
#       if defined(__has_builtin) && __has_builtin(__builtin_debugtrap)
#           define BREAKPOINT() __builtin_debugtrap()
#       else
#           include <csignal>
#           define BREAKPOINT() raise(SIGTRAP)
#       endif
#   else
#       include <csignal>
#       define BREAKPOINT() raise(SIGTRAP)
#   endif
#endif // NDEBUG

}
#endif //PICTOR_BASIC_HPP
