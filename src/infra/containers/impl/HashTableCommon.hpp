#ifndef HASHTABLE_COMMON_HPP
#define HASHTABLE_COMMON_HPP

/**
 * @file HashTableCommon.hpp
 * @brief LinkedHashTable / FlatHashTable 共享的哈希表工具（终结器、指纹、掩码、
 *        2 的幂取整、分组运算与透明哈希探测），避免两份实现各自重复维护。
 *
 * @notice 全部函数均为 constexpr 且 noexcept；仅依赖 C++23 标准设施。
 */

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

#include <infra/common/SIMDControlByte.hpp>
#include <infra/math/Hash.hpp>

namespace infra {
namespace impl {

using MaskType = SIMDControlByte::MaskType;

// 控制字节组大小（16 槽）。
constexpr std::size_t GroupSize = SIMDControlByte::GroupSize;

// --------------------------------------------------------------------------
// 哈希终结器：扩散熵，使弱哈希（恒等、步进等）在 2 的幂桶数下仍能良好分布。
// 算法本体统一位于 infra/math/Hash.hpp（hash::mixHash → splitmix64 / fmix32）。
// --------------------------------------------------------------------------
constexpr inline size_t mixHash(size_t X) noexcept {
    return hash::mixHash(X);
}

// 取（混合后）哈希的高 7 位：0..127，永不为 0xFF 空标记。
constexpr std::uint8_t getFingerprintOf(size_t HashValue) noexcept {
    return static_cast<std::uint8_t>(HashValue >> (sizeof(size_t) * 8 - 7));
}

// 16 槽组内位于 `From` 及其之后的控制字节槽位掩码。
constexpr MaskType getTailMask(size_t From) noexcept {
    return static_cast<MaskType>(~((MaskType{1} << From) - 1));
}

// 2 的幂向上取整（下限 16，上限为最高位）。
constexpr inline size_t roundupPowerOfTwo(size_t Value) noexcept {
    if (Value <= 16) {
        return 16;
    }
    const size_t Top = size_t{1} << (std::numeric_limits<size_t>::digits - 1);
    if (Value > Top) {
        return Top;
    }
    size_t P = 16;
    while (P < Value) {
        P <<= 1;
    }
    return P;
}

// 槽位下标 -> 控制字节组下标 / 组内偏移。
constexpr size_t getGroupIndexOf(size_t SlotIndex) noexcept {
    return SlotIndex / GroupSize;
}

constexpr size_t getSlotInGroup(size_t SlotIndex) noexcept {
    return SlotIndex % GroupSize;
}

// --------------------------------------------------------------------------
// 透明（异构）查找探测: 当 Hash 与 KeyEqual 均声明 is_transparent 时
// （如 infra::hash::TransparentHash 配合 std::equal_to<>），find/contains/at/
// erase 等接口接受可转换的异构键（如 StringView → String），零临时 key 构造。
// --------------------------------------------------------------------------
template<typename F, typename = void>
struct IsTransparent : std::false_type {};
template<typename F>
struct IsTransparent<F, std::void_t<typename F::is_transparent>> : std::true_type {};

template<typename Hash, typename KeyEqual>
inline constexpr bool IsTransparentLookupV =
    IsTransparent<Hash>::value && IsTransparent<KeyEqual>::value;

// std::pair 探测（insert 的 pair 分解路径用）。
template<typename T>
struct IsPair : std::false_type {};
template<typename First, typename Second>
struct IsPair<std::pair<First, Second>> : std::true_type {};

} // namespace impl
} // namespace infra
#endif
