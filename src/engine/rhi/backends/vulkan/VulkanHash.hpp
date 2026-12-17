// VulkanHash.hpp — FNV-1a 64 位增量哈希(兼容键/缓存键用).

#pragma once

#include <cstdint>
#include <span>
#include <type_traits>

namespace pictor::rhi {

constexpr uint64_t FnvOffsetBasis = 14695981039346656037ull;
constexpr uint64_t FnvPrime = 1099511628211ull;

template <typename T, typename = std::enable_if_t<std::is_integral_v<T>>>
inline void hashValue(uint64_t &Hash, T Value) noexcept {
    using U = std::make_unsigned_t<T>;
    U Raw = static_cast<U>(Value);
    for (size_t I = 0; I < sizeof(U); ++I) {
        Hash ^= static_cast<uint8_t>(Raw & 0xFF);
        Hash *= FnvPrime;
        Raw >>= 8;
    }
}

inline void hashBytes(uint64_t &Hash, std::span<const std::byte> Bytes) noexcept {
    for (const auto Byte : Bytes) {
        Hash ^= static_cast<uint8_t>(Byte);
        Hash *= FnvPrime;
    }
}

} // namespace pictor::rhi
