#ifndef PICTOR_BASICTOOLS_HPP
#define PICTOR_BASICTOOLS_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>

#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__))
#  include <immintrin.h> // _mm_pause
#endif

namespace infra{

[[nodiscard]] constexpr size_t alignup(size_t Value, size_t Alignment) noexcept {
    return (Value + Alignment - 1) & ~(Alignment - 1);
}

[[nodiscard]] constexpr bool isPowerOfTwo(size_t Value) noexcept {
    return (Value != 0 && (Value & (Value - 1)) == 0);
}

inline void relax() noexcept {
#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__))
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __yield();
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

}
#endif //PICTOR_BASICTOOLS_HPP
