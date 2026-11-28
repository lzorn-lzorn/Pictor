//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_HASHING_HPP
#define PICTOR_INFRA_HASHING_HPP

/**
 * @file Hashing.hpp
 * @brief 字符串哈希(infra::hash): FNV-1a 64 主哈希 + 透明哈希 + std::hash 特化。
 *
 * 承诺(库合同):
 * - FNV-1a 64 跨平台确定: 单元按小端字节序分解, 不受平台端序影响;
 * - 哈希值不跨版本稳定 —— 存档/网络引用驻留名索引, 不存哈希;
 * - 容器(FlatHashTable/unordered_map)内部有自己的终结器/混洗, 这里只提供原值。
 * 异构查找: TransparentHash 配 std::equal_to<>(C++14 起生效, C++11 下标记无害)。
 */

#include <cstddef>
#include <cstdint>
#include <functional>

#include <infra/common/VersionCompatibility.hpp>
#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/FixedString.hpp>
#include <infra/string/detail/StringView.hpp>

namespace infra{
namespace hash{
constexpr std::uint64_t FnvOffsetBasis64 = 14695981039346656037ULL;
constexpr std::uint64_t FnvPrime64       = 1099511628211ULL;

/**
 * @brief FNV-1a 64: 原始字节序列
 * @param Data 字节序列
 * @param ByteCount 字节数
 * @return 64 位哈希(不混洗; 容器层会自行混洗)
 */
CONSTEXPR inline std::uint64_t fnv1a64(const void *Data, std::size_t ByteCount) noexcept {
    const auto *Bytes   = static_cast<const std::uint8_t *>(Data);
    std::uint64_t Value = FnvOffsetBasis64;
    for (std::size_t I = 0; I < ByteCount; ++I) {
        Value ^= Bytes[I];
        Value *= FnvPrime64;
    }
    return Value;
}

namespace hash_detail{
// 多字节单元(char16_t/char32_t): 按小端字节序分解 → 跨平台确定
template<typename CharType>
CONSTEXPR inline std::uint64_t fnv1a64ViewImpl(BasicStringView<CharType> View,
                                                        std::false_type) noexcept {
    std::uint64_t Value = FnvOffsetBasis64;
    for (std::size_t I = 0; I < View.size(); ++I) {
        const auto Unit = static_cast<std::uint32_t>(static_cast<typename std::make_unsigned<CharType>::type>(View[I]));
        Value ^= Unit & 0xFFu;
        Value *= FnvPrime64;
        Value ^= (Unit >> 8) & 0xFFu;
        Value *= FnvPrime64;
        if (sizeof(CharType) == 4) {
            Value ^= (Unit >> 16) & 0xFFu;
            Value *= FnvPrime64;
            Value ^= (Unit >> 24) & 0xFFu;
            Value *= FnvPrime64;
        }
    }
    return Value;
}

// 单字节单元(char): 直接走原始字节路径 → 与 fnv1a64(void*, n) 完全一致
// (驻留表 load 以原始字节哈希, 查找以视图哈希, 两者必须一致)
template<typename CharType>
CONSTEXPR inline std::uint64_t fnv1a64ViewImpl(BasicStringView<CharType> View, std::true_type) noexcept {
    return fnv1a64(View.data(), View.size());
}
} // namespace hash_detail

/**
 * @brief FNV-1a 64: 字符串视图(char 与原始字节版一致; 多字节单元按小端分解 → 跨平台确定)
 * @param View 输入视图
 * @return 64 位哈希
 */
template<typename CharType>
CONSTEXPR inline std::uint64_t fnv1a64(BasicStringView<CharType> View) noexcept {
    return hash_detail::fnv1a64ViewImpl(View, std::integral_constant<bool, sizeof(CharType) == 1>());
}

/**
 * @brief FNV-1a 64: ASCII 大小写折叠(仅 A-Z 折叠)
 * @param View 输入视图
 * @return 64 位哈希(与 equalsCaseInsensitive 语义配对)
 */
template<typename CharType>
inline std::uint64_t foldCaseAscii(BasicStringView<CharType> View) noexcept {
    std::uint64_t Value = FnvOffsetBasis64;
    for (std::size_t I = 0; I < View.size(); ++I) {
        auto Unit = static_cast<std::uint32_t>(static_cast<typename std::make_unsigned<CharType>::type>(View[I]));
        if (Unit >= 'A' && Unit <= 'Z') {
            Unit += 32;
        }
        Value ^= Unit & 0xFFu;
        Value *= FnvPrime64;
        Value ^= (Unit >> 8) & 0xFFu;
        Value *= FnvPrime64;
        if (sizeof(CharType) == 4) {
            Value ^= (Unit >> 16) & 0xFFu;
            Value *= FnvPrime64;
            Value ^= (Unit >> 24) & 0xFFu;
            Value *= FnvPrime64;
        }
    }
    return Value;
}

/**
 * @brief 透明哈希: 配合 std::equal_to<> 实现异构查找
 * @note 容器需为 C++14 及以上才启用异构重载; C++11 下作为普通哈希使用。
 *       示例: std::unordered_map<String, T, infra::hash::TransparentHash, std::equal_to<>>
 *       → 可直接以 StringView / const char* 查找, 零临时构造
 */
struct TransparentHash {
    using is_transparent = void;

    template<typename CharType>
    std::size_t operator()(BasicStringView<CharType> View) const noexcept {
        return static_cast<std::size_t>(fnv1a64(View));
    }

    std::size_t operator()(const char *Str) const noexcept {
        return static_cast<std::size_t>(fnv1a64(StringView(Str)));
    }

    template<typename CharType, typename CowPolicy, typename SsoPolicy>
    std::size_t operator()(const BasicString<CharType, CowPolicy, SsoPolicy> &S) const noexcept {
        return static_cast<std::size_t>(fnv1a64(S.view()));
    }

    template<std::size_t N, typename CharType>
    std::size_t operator()(const FixedString<N, CharType> &S) const noexcept {
        return static_cast<std::size_t>(fnv1a64(S.view()));
    }
};
} // namespace hash
} // namespace infra

namespace std{
/** @brief std::hash 特化: 视图(异构容器键的入口) */
template<typename CharType>
struct hash<infra::BasicStringView<CharType> > {
    std::size_t operator()(infra::BasicStringView<CharType> View) const noexcept {
        return static_cast<std::size_t>(infra::hash::fnv1a64(View));
    }
};

/** @brief std::hash 特化: 拥有字符串 */
template<typename CharType, typename CowPolicy, typename SsoPolicy>
struct hash<infra::BasicString<CharType, CowPolicy, SsoPolicy> > {
    std::size_t operator()(
        const infra::BasicString<CharType, CowPolicy, SsoPolicy> &S) const noexcept {
        return static_cast<std::size_t>(infra::hash::fnv1a64(S.view()));
    }
};

/** @brief std::hash 特化: 定长字符串 */
template<std::size_t N, typename CharType>
struct hash<infra::FixedString<N, CharType> > {
    std::size_t operator()(const infra::FixedString<N, CharType> &S) const noexcept {
        return static_cast<std::size_t>(infra::hash::fnv1a64(S.view()));
    }
};
} // namespace std

#endif //PICTOR_INFRA_HASHING_HPP
