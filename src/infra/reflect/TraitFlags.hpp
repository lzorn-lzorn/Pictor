#pragma once
// TraitFlags.hpp — 类型特征位掩码(生命周期/内存/值语义事实)。
//
// 全部由编译期 std:: traits 与 requires 检测折叠而成; 消费端按位判定
// 生成策略(平凡析构可省销毁、可平凡搬迁则移动 = memcpy 等)。

#include <cstdint>
#include <functional>
#include <ostream>
#include <type_traits>
#include <utility>

namespace infra {

/**
 * @brief 类型特征位(可组合; 与 computeTraits 配合)
 */
enum class ETraitFlag : uint32_t {
    None                     = 0,
    Polymorphic              = 1u << 0,   // 有虚函数(支持基类指针动态识别)
    Abstract                 = 1u << 1,   // 纯虚类型, 不可直接构造
    Final                    = 1u << 2,
    StandardLayout           = 1u << 3,
    Aggregate                = 1u << 4,
    TriviallyDestructible    = 1u << 5,   // 可省 __gc/销毁路径
    TriviallyCopyable        = 1u << 6,   // push 可用 memcpy
    TriviallyRelocatable     = 1u << 7,   // 移动 = 字节搬移(近似)
    CopyConstructible        = 1u << 8,
    MoveConstructible        = 1u << 9,
    NothrowDefault           = 1u << 10,
    NothrowCopy              = 1u << 11,
    NothrowMove              = 1u << 12,
    HasVirtualDtor           = 1u << 13,  // 多态基销毁必须走虚析构
    HasEquals                = 1u << 14,  // 有 operator==(自动 __eq)
    HasCompare               = 1u << 15,  // 有 operator<(自动 __lt/__le)
    HasHash                  = 1u << 16,
    HasToString              = 1u << 17,  // 有 to_string/operator<<
    Empty                    = 1u << 18,  // 空类
};

[[nodiscard]] constexpr ETraitFlag operator|(ETraitFlag Left, ETraitFlag Right) noexcept {
    return static_cast<ETraitFlag>(static_cast<uint32_t>(Left) | static_cast<uint32_t>(Right));
}

[[nodiscard]] constexpr ETraitFlag operator&(ETraitFlag Left, ETraitFlag Right) noexcept {
    return static_cast<ETraitFlag>(static_cast<uint32_t>(Left) & static_cast<uint32_t>(Right));
}

/**
 * @brief 掩码中是否含指定特征位
 * @param Mask 掩码
 * @param Flag 待查位
 * @return 是否置位
 */
[[nodiscard]] constexpr bool hasTrait(ETraitFlag Mask, ETraitFlag Flag) noexcept {
    return (Mask & Flag) == Flag;
}

namespace impl {

template <typename Ty, typename = void>
inline constexpr bool HasEquals = false;
template <typename Ty>
inline constexpr bool HasEquals<Ty,
    std::void_t<decltype(std::declval<const Ty &>() == std::declval<const Ty &>())>> = true;

template <typename Ty, typename = void>
inline constexpr bool HasLess = false;
template <typename Ty>
inline constexpr bool HasLess<Ty,
    std::void_t<decltype(std::declval<const Ty &>() < std::declval<const Ty &>())>> = true;

template <typename Ty, typename = void>
inline constexpr bool HasStdHash = false;
template <typename Ty>
inline constexpr bool HasStdHash<Ty,
    std::void_t<decltype(std::hash<Ty>{}(std::declval<const Ty &>()))>> = true;

// 成员 to_string 检测(返回可转 string 之物)
template <typename Ty, typename = void>
inline constexpr bool HasMemberToString = false;
template <typename Ty>
inline constexpr bool HasMemberToString<Ty,
    std::void_t<decltype(std::declval<const Ty &>().to_string())>> = true;

// 流插入检测(operator<<)
template <typename Ty, typename = void>
inline constexpr bool HasStreamInsert = false;
template <typename Ty>
inline constexpr bool HasStreamInsert<Ty,
    std::void_t<decltype(std::declval<std::ostream &>() << std::declval<const Ty &>())>> = true;

// 平凡可搬迁近似: 可平凡拷贝, 或(平凡移动构造 + 平凡析构)
template <typename Ty>
inline constexpr bool IsTriviallyRelocatable =
    std::is_trivially_copyable_v<Ty> ||
    (std::is_trivially_move_constructible_v<Ty> && std::is_trivially_destructible_v<Ty>);

} // namespace impl

/**
 * @brief 编译期计算类型的完整特征掩码
 * @tparam Ty 目标类型
 * @return 特征掩码(constexpr)
 */
template <typename Ty>
[[nodiscard]] constexpr ETraitFlag computeTraits() noexcept {
    ETraitFlag Mask = ETraitFlag::None;
    if constexpr (std::is_polymorphic_v<Ty>) {
        Mask = Mask | ETraitFlag::Polymorphic;
    }
    if constexpr (std::is_abstract_v<Ty>) {
        Mask = Mask | ETraitFlag::Abstract;
    }
    if constexpr (std::is_final_v<Ty>) {
        Mask = Mask | ETraitFlag::Final;
    }
    if constexpr (std::is_standard_layout_v<Ty>) {
        Mask = Mask | ETraitFlag::StandardLayout;
    }
    if constexpr (std::is_aggregate_v<Ty>) {
        Mask = Mask | ETraitFlag::Aggregate;
    }
    if constexpr (std::is_trivially_destructible_v<Ty>) {
        Mask = Mask | ETraitFlag::TriviallyDestructible;
    }
    if constexpr (std::is_trivially_copyable_v<Ty>) {
        Mask = Mask | ETraitFlag::TriviallyCopyable;
    }
    if constexpr (impl::IsTriviallyRelocatable<Ty>) {
        Mask = Mask | ETraitFlag::TriviallyRelocatable;
    }
    if constexpr (std::is_copy_constructible_v<Ty>) {
        Mask = Mask | ETraitFlag::CopyConstructible;
    }
    if constexpr (std::is_move_constructible_v<Ty>) {
        Mask = Mask | ETraitFlag::MoveConstructible;
    }
    if constexpr (std::is_nothrow_default_constructible_v<Ty>) {
        Mask = Mask | ETraitFlag::NothrowDefault;
    }
    if constexpr (std::is_nothrow_copy_constructible_v<Ty>) {
        Mask = Mask | ETraitFlag::NothrowCopy;
    }
    if constexpr (std::is_nothrow_move_constructible_v<Ty>) {
        Mask = Mask | ETraitFlag::NothrowMove;
    }
    if constexpr (std::has_virtual_destructor_v<Ty>) {
        Mask = Mask | ETraitFlag::HasVirtualDtor;
    }
    if constexpr (impl::HasEquals<Ty>) {
        Mask = Mask | ETraitFlag::HasEquals;
    }
    if constexpr (impl::HasLess<Ty>) {
        Mask = Mask | ETraitFlag::HasCompare;
    }
    if constexpr (impl::HasStdHash<Ty>) {
        Mask = Mask | ETraitFlag::HasHash;
    }
    if constexpr (impl::HasMemberToString<Ty> || impl::HasStreamInsert<Ty>) {
        Mask = Mask | ETraitFlag::HasToString;
    }
    if constexpr (std::is_empty_v<Ty>) {
        Mask = Mask | ETraitFlag::Empty;
    }
    return Mask;
}

} // namespace infra
