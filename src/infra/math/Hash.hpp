//
// Hash.hpp — 哈希算法统一入口(infra/math): 全部哈希算法集中于此
//
//   xxHash64        — 强哈希; Tag 的冻结 id 哈希(seed = 0), 属档案格式的一部分, 永久冻结
//   fnv1a64         — 字符串主哈希(驻留表/透明哈希路径)
//   foldCaseAscii   — ASCII 大小写折叠哈希(与 equalsCaseInsensitive 语义配对)
//   splitmix64/fmix32/mixHash — 容器终结器(弱哈希在 2 的幂桶数下仍良好分布)
//   TransparentHash — 异构查找适配器(配合 std::equal_to<>)
//   std::hash 特化  — BasicStringView / BasicString / FixedString
//
// 跨平台确定性: 一切多字节读取均按小端字节序逐字节组装/分解, 不受平台端序影响。
//
// @notice 哈希稳定性分两档:
//   - fnv1a64 / foldCaseAscii / TransparentHash / mixHash: 不承诺跨版本稳定 ——
//     存档/网络引用驻留名索引, 不存哈希; 容器内部另有终结器/混洗;
//   - xxHash64(seed = 0): 被 Tag 用作唯一持久化 id, 永不更改(由 golden 向量锁定),
//     任何调整只能经存档版本号迁移。
//

#ifndef INFRA_MATH_HASH_HPP
#define INFRA_MATH_HASH_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <type_traits>

#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/FixedString.hpp>
#include <infra/string/detail/StringView.hpp>

namespace pictor::infra{
namespace hash{

// ===========================================================================
// xxHash64(seed 默认 0)
// ===========================================================================

constexpr uint64_t XxhPrime1 = 11400714785074694791ULL;
constexpr uint64_t XxhPrime2 = 14029467366897019727ULL;
constexpr uint64_t XxhPrime3 = 1609587929392839161ULL;
constexpr uint64_t XxhPrime4 = 9650029242287828579ULL;
constexpr uint64_t XxhPrime5 = 2870177450012600261ULL;

namespace impl{

constexpr uint64_t xxhRotateLeft(uint64_t Value, int Count) noexcept {
    return (Value << Count) | (Value >> (64 - Count));
}

/**
 * @brief 字节源抽象: 核心算法只依赖 size()/byteAt(Index);
 *        原始字节与多字节字符单元(char16_t/char32_t 按小端分解)共用同一实现。
 */
struct RawByteSource {
    const uint8_t *Data;
    size_t ByteCount;

    constexpr size_t size() const noexcept {
        return ByteCount;
    }

    constexpr uint8_t byteAt(size_t Index) const noexcept {
        return Data[Index];
    }
};

template<typename CharType>
struct ViewByteSource {
    BasicStringView<CharType> View;

    constexpr size_t size() const noexcept {
        return View.size() * sizeof(CharType);
    }

    constexpr uint8_t byteAt(size_t Index) const noexcept {
        const auto Unit = static_cast<uint32_t>(
            static_cast<std::make_unsigned_t<CharType> >(View.data()[Index / sizeof(CharType)]));
        return static_cast<uint8_t>(Unit >> (8 * (Index % sizeof(CharType))));
    }
};

template<typename Source>
constexpr uint64_t xxhReadU64(const Source &Src, size_t Index) noexcept {
    return static_cast<uint64_t>(Src.byteAt(Index)) |
           (static_cast<uint64_t>(Src.byteAt(Index + 1)) << 8) |
           (static_cast<uint64_t>(Src.byteAt(Index + 2)) << 16) |
           (static_cast<uint64_t>(Src.byteAt(Index + 3)) << 24) |
           (static_cast<uint64_t>(Src.byteAt(Index + 4)) << 32) |
           (static_cast<uint64_t>(Src.byteAt(Index + 5)) << 40) |
           (static_cast<uint64_t>(Src.byteAt(Index + 6)) << 48) |
           (static_cast<uint64_t>(Src.byteAt(Index + 7)) << 56);
}

template<typename Source>
constexpr uint32_t xxhReadU32(const Source &Src, size_t Index) noexcept {
    return static_cast<uint32_t>(Src.byteAt(Index)) |
           (static_cast<uint32_t>(Src.byteAt(Index + 1)) << 8) |
           (static_cast<uint32_t>(Src.byteAt(Index + 2)) << 16) |
           (static_cast<uint32_t>(Src.byteAt(Index + 3)) << 24);
}

constexpr uint64_t xxhRound64(uint64_t Acc, uint64_t Input) noexcept {
    Acc += Input * XxhPrime2;
    Acc = xxhRotateLeft(Acc, 31);
    Acc *= XxhPrime1;
    return Acc;
}

constexpr uint64_t xxhMergeRound64(uint64_t Acc, uint64_t Value) noexcept {
    Value = xxhRound64(0, Value);
    Acc ^= Value;
    Acc = Acc * XxhPrime1 + XxhPrime4;
    return Acc;
}

template<typename Source>
constexpr uint64_t xxHash64Core(const Source &Src, uint64_t Seed) noexcept {
    const size_t Length = Src.size();
    size_t Index       = 0;
    uint64_t Hash;
    if (Length >= 32) {
        uint64_t V1 = Seed + XxhPrime1 + XxhPrime2;
        uint64_t V2 = Seed + XxhPrime2;
        uint64_t V3 = Seed;
        uint64_t V4 = Seed - XxhPrime1;
        const size_t Limit = Length - 32;
        do {
            V1 = xxhRound64(V1, xxhReadU64(Src, Index));
            Index += 8;
            V2 = xxhRound64(V2, xxhReadU64(Src, Index));
            Index += 8;
            V3 = xxhRound64(V3, xxhReadU64(Src, Index));
            Index += 8;
            V4 = xxhRound64(V4, xxhReadU64(Src, Index));
            Index += 8;
        } while (Index <= Limit);
        Hash = xxhRotateLeft(V1, 1) + xxhRotateLeft(V2, 7) +
               xxhRotateLeft(V3, 12) + xxhRotateLeft(V4, 18);
        Hash = xxhMergeRound64(Hash, V1);
        Hash = xxhMergeRound64(Hash, V2);
        Hash = xxhMergeRound64(Hash, V3);
        Hash = xxhMergeRound64(Hash, V4);
    } else {
        Hash = Seed + XxhPrime5;
    }
    Hash += static_cast<uint64_t>(Length);
    while (Index + 8 <= Length) {
        const uint64_t K = xxhRound64(0, xxhReadU64(Src, Index));
        Hash ^= K;
        Hash = xxhRotateLeft(Hash, 27) * XxhPrime1 + XxhPrime4;
        Index += 8;
    }
    if (Index + 4 <= Length) {
        Hash ^= static_cast<uint64_t>(xxhReadU32(Src, Index)) * XxhPrime1;
        Hash = xxhRotateLeft(Hash, 23) * XxhPrime2 + XxhPrime3;
        Index += 4;
    }
    while (Index < Length) {
        Hash ^= static_cast<uint64_t>(Src.byteAt(Index)) * XxhPrime5;
        Hash = xxhRotateLeft(Hash, 11) * XxhPrime1;
        ++Index;
    }
    Hash ^= Hash >> 33;
    Hash *= XxhPrime2;
    Hash ^= Hash >> 29;
    Hash *= XxhPrime3;
    Hash ^= Hash >> 32;
    return Hash;
}

} // namespace impl

/**
 * @brief xxHash64: 原始字节序列(seed 默认 0; Tag 的冻结 id 哈希)
 * @param Data 字节序列(const uint8_t*; constexpr 可求值)
 * @param ByteCount 字节数
 * @param Seed 种子(0 = 无种子)
 * @return 64 位哈希
 */
constexpr uint64_t xxHash64(const uint8_t *Data, size_t ByteCount, uint64_t Seed = 0) noexcept {
    return impl::xxHash64Core(impl::RawByteSource{Data, ByteCount}, Seed);
}

/**
 * @brief xxHash64: 原始字节序列的运行时便捷重载
 * @note const void* → uint8_t* 的转换在 C++23 常量表达式中不被允许,
 *       故本重载非 constexpr; 常量求值场景请用 const uint8_t* 或视图重载。
 */
inline uint64_t xxHash64(const void *Data, size_t ByteCount, uint64_t Seed = 0) noexcept {
    return xxHash64(static_cast<const uint8_t *>(Data), ByteCount, Seed);
}

/**
 * @brief xxHash64: 字符串视图(多字节单元按小端分解 → 跨平台确定)
 * @param View 输入视图
 * @param Seed 种子(0 = 无种子)
 * @return 64 位哈希
 * @note 全部经单元值读取(char 亦不例外): 常量表达式中不允许对象指针类型互转
 *       (const char* → const uint8_t*), 值路径保证 constexpr 可用。
 */
template<typename CharType>
constexpr uint64_t xxHash64(BasicStringView<CharType> View, uint64_t Seed = 0) noexcept {
    return impl::xxHash64Core(impl::ViewByteSource<CharType>{View}, Seed);
}

// ===========================================================================
// FNV-1a 64
// ===========================================================================

constexpr uint64_t FnvOffsetBasis64 = 14695981039346656037ULL;
constexpr uint64_t FnvPrime64       = 1099511628211ULL;

/**
 * @brief FNV-1a 64: 原始字节序列(const uint8_t*; constexpr 可求值)
 * @param Data 字节序列
 * @param ByteCount 字节数
 * @return 64 位哈希(不混洗; 容器层会自行混洗)
 */
constexpr uint64_t fnv1a64(const uint8_t *Data, size_t ByteCount) noexcept {
    uint64_t Value = FnvOffsetBasis64;
    for (const uint8_t B : std::span<const uint8_t>(Data, ByteCount)) {
        Value ^= B;
        Value *= FnvPrime64;
    }
    return Value;
}

/**
 * @brief FNV-1a 64: 原始字节序列的运行时便捷重载
 */
inline uint64_t fnv1a64(const void *Data, size_t ByteCount) noexcept {
    return fnv1a64(static_cast<const uint8_t *>(Data), ByteCount);
}

/**
 * @brief FNV-1a 64: 字符串视图(char 与原始字节版一致; 多字节单元按小端分解 → 跨平台确定)
 * @param View 输入视图
 * @return 64 位哈希
 * @note 全部经单元值读取(char 亦不例外): 常量表达式中不允许对象指针类型互转,
 *       值路径保证 constexpr 可用; char 负值(0x80..0xFF)经无符号化后取低 8 位,
 *       与 fnv1a64(const uint8_t*, n) 的逐字节语义完全一致。
 */
template<typename CharType>
constexpr uint64_t fnv1a64(BasicStringView<CharType> View) noexcept {
    uint64_t Value = FnvOffsetBasis64;
    for (const CharType C : View) {
        const auto Unit = static_cast<uint32_t>(static_cast<std::make_unsigned_t<CharType> >(C));
        Value ^= Unit & 0xFFu;
        Value *= FnvPrime64;
        if constexpr (sizeof(CharType) >= 2) {
            Value ^= (Unit >> 8) & 0xFFu;
            Value *= FnvPrime64;
        }
        if constexpr (sizeof(CharType) == 4) {
            Value ^= (Unit >> 16) & 0xFFu;
            Value *= FnvPrime64;
            Value ^= (Unit >> 24) & 0xFFu;
            Value *= FnvPrime64;
        }
    }
    return Value;
}

/**
 * @brief FNV-1a 64: ASCII 大小写折叠(仅 A-Z 折叠)
 * @param View 输入视图
 * @return 64 位哈希(与 equalsCaseInsensitive 语义配对)
 */
template<typename CharType>
uint64_t foldCaseAscii(BasicStringView<CharType> View) noexcept {
    uint64_t Value = FnvOffsetBasis64;
    for (const CharType C : View) {
        auto Unit = static_cast<uint32_t>(static_cast<std::make_unsigned_t<CharType> >(C));
        if (Unit >= 'A' && Unit <= 'Z') {
            Unit += 32;
        }
        Value ^= Unit & 0xFFu;
        Value *= FnvPrime64;
        if constexpr (sizeof(CharType) >= 2) {
            Value ^= (Unit >> 8) & 0xFFu;
            Value *= FnvPrime64;
        }
        if constexpr (sizeof(CharType) == 4) {
            Value ^= (Unit >> 16) & 0xFFu;
            Value *= FnvPrime64;
            Value ^= (Unit >> 24) & 0xFFu;
            Value *= FnvPrime64;
        }
    }
    return Value;
}

// ===========================================================================
// 容器终结器(哈希表桶分布)
// ===========================================================================

/** @brief splitmix64 终结器: 扩散熵, 供 64 位平台哈希表使用 */
constexpr uint64_t splitmix64(uint64_t Value) noexcept {
    Value += 0x9e3779b97f4a7c15ULL;
    Value = (Value ^ (Value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    Value = (Value ^ (Value >> 27)) * 0x94d049bb133111ebULL;
    return Value ^ (Value >> 31);
}

/** @brief murmur3 fmix32 终结器: 扩散熵, 供 32 位平台哈希表使用 */
constexpr uint32_t fmix32(uint32_t Value) noexcept {
    Value ^= Value >> 16;
    Value *= 0x85ebca6bU;
    Value ^= Value >> 13;
    Value *= 0xc2b2ae35U;
    Value ^= Value >> 16;
    return Value;
}

/**
 * @brief 终结器入口: 按 sizeof(size_t) 选择 64/32 位变体
 * @param Value 原始哈希(可能是弱哈希: 恒等、步进等)
 * @return 混洗后的哈希, 在 2 的幂桶数下仍能良好分布
 */
constexpr size_t mixHash(size_t Value) noexcept {
    if constexpr (sizeof(size_t) == 8) {
        return static_cast<size_t>(splitmix64(static_cast<uint64_t>(Value)));
    }
    else {
        return static_cast<size_t>(fmix32(static_cast<uint32_t>(Value)));
    }
}

// ===========================================================================
// 透明哈希(异构查找)
// ===========================================================================

/**
 * @brief 透明哈希: 配合 std::equal_to<> 实现异构查找
 * @note 透明查找自 C++14 起为标准库特性, C++23 下恒生效。
 *       示例: std::unordered_map<String, T, pictor::infra::hash::TransparentHash, std::equal_to<>>
 *       → 可直接以 StringView / const char* 查找, 零临时构造
 */
struct TransparentHash {
    using is_transparent = void;

    template<typename CharType>
    size_t operator()(BasicStringView<CharType> View) const noexcept {
        return static_cast<size_t>(fnv1a64(View));
    }

    size_t operator()(const char *Str) const noexcept {
        return static_cast<size_t>(fnv1a64(StringView(Str)));
    }

    template<typename CharType, typename CowPolicy, typename SsoPolicy>
    size_t operator()(const BasicString<CharType, CowPolicy, SsoPolicy> &S) const noexcept {
        return static_cast<size_t>(fnv1a64(S.view()));
    }

    template<size_t N, typename CharType>
    size_t operator()(const FixedString<N, CharType> &S) const noexcept {
        return static_cast<size_t>(fnv1a64(S.view()));
    }
};

} // namespace hash
} // namespace pictor::infra

namespace std{
/** @brief std::hash 特化: 视图(异构容器键的入口) */
template<typename CharType>
struct hash<pictor::infra::BasicStringView<CharType> > {
    size_t operator()(pictor::infra::BasicStringView<CharType> View) const noexcept {
        return static_cast<size_t>(pictor::infra::hash::fnv1a64(View));
    }
};

/** @brief std::hash 特化: 拥有字符串 */
template<typename CharType, typename CowPolicy, typename SsoPolicy>
struct hash<pictor::infra::BasicString<CharType, CowPolicy, SsoPolicy> > {
    size_t operator()(
        const pictor::infra::BasicString<CharType, CowPolicy, SsoPolicy> &S) const noexcept {
        return static_cast<size_t>(pictor::infra::hash::fnv1a64(S.view()));
    }
};

/** @brief std::hash 特化: 定长字符串 */
template<size_t N, typename CharType>
struct hash<pictor::infra::FixedString<N, CharType> > {
    size_t operator()(const pictor::infra::FixedString<N, CharType> &S) const noexcept {
        return static_cast<size_t>(pictor::infra::hash::fnv1a64(S.view()));
    }
};
} // namespace std

#endif // INFRA_MATH_HASH_HPP
