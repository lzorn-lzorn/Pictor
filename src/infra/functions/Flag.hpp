#pragma once
// ============================================================================
// Flag.hpp — 枚举位集 (infra::Flags): 全部操作折叠为单条位运算指令
// ============================================================================
// 设计目标: 与手写位运算等价的运行时成本。每个操作都是 O(1) 的单条
// and/or/xor/not; 置位数统计与遍历走硬件指令 popcnt / tzcnt+blsr。
// 函数均为 constexpr/noexcept 的平凡内联, 8 字节以内按值传参走寄存器。
//
// 重载集刻意保持最小: 每个二元运算只有 3 个候选
//   (成员 Flags|Flags、成员 Flags|Enum、自由 Enum|Flags),
// 刻意不提供 裸枚举|裸枚举 与 ~裸枚举 的重载 —— 纯枚举组合的返回类型
// 会与其它模块自定义的 enum operator| 产生歧义, 组合应从 Flags(枚举) 开始。
// ============================================================================

#include <bit>
#include <cstdint>
#include <type_traits>

namespace infra
{
/**
 * @brief 位集枚举约束: 可作为 Flags 底层的枚举类型.
 * @note 底层类型必须为无符号整型且宽度不超过 8 字节, 消除整型提升歧义,
 *       保证 ~/移位等运算被编译器折叠为最干净的单条指令.
 */
template<typename EnumType>
concept EnumFlag = std::is_enum_v<EnumType>
    && std::is_unsigned_v<std::underlying_type_t<EnumType>>
    && sizeof(std::underlying_type_t<EnumType>) <= 8;

/**
 * @brief 枚举位集的 CRTP 基类: 每个成员都是一条位运算, 无堆分配与临时状态.
 * @tparam EnumType 底层枚举(满足 EnumFlag 约束);
 * @tparam Derived  派生类型(CRTP), 使运算符返回具体 Flags 类型.
 * @note 内部掩码 Value 为 public: 允许序列化/哈希/后端转换等场景直接与
 *       底层整型互操作(与 std::bitset 公开内部表示的契约一致).
 */
template<EnumFlag EnumType, typename Derived>
struct FlagsBase {
    using Underlying = std::underlying_type_t<EnumType>;

    Underlying Value = 0;

    // ---- 构造 ----

    constexpr FlagsBase() noexcept = default;

    /** @brief 单枚枚举值 -> 位集. */
    constexpr FlagsBase(EnumType Flag) noexcept : Value(static_cast<Underlying>(Flag)) {}

    /** @brief 底层掩码直接构造(序列化/反序列化等裸整型位集场景). */
    explicit constexpr FlagsBase(Underlying Mask) noexcept : Value(Mask) {}

    // ---- 组合(纯函数, 直接构造返回值, 不产生中间对象) ----

    /** @brief 并集. */
    [[nodiscard]] constexpr Derived operator|(FlagsBase Other) const noexcept { return Derived(Value | Other.Value); }
    /** @brief 对称差. */
    [[nodiscard]] constexpr Derived operator^(FlagsBase Other) const noexcept { return Derived(Value ^ Other.Value); }
    /** @brief 交集. */
    [[nodiscard]] constexpr Derived operator&(FlagsBase Other) const noexcept { return Derived(Value & Other.Value); }
    /** @brief 按位取反. */
    [[nodiscard]] constexpr Derived operator~() const noexcept { return Derived(static_cast<Underlying>(~Value)); }

    // ---- 与裸枚举混用(右侧) ----

    [[nodiscard]] constexpr Derived operator|(EnumType Flag) const noexcept { return Derived(Value | static_cast<Underlying>(Flag)); }
    [[nodiscard]] constexpr Derived operator^(EnumType Flag) const noexcept { return Derived(Value ^ static_cast<Underlying>(Flag)); }
    [[nodiscard]] constexpr Derived operator&(EnumType Flag) const noexcept { return Derived(Value & static_cast<Underlying>(Flag)); }

    // ---- 复合赋值 ----

    constexpr Derived& operator|=(FlagsBase Other) noexcept { Value |= Other.Value; return static_cast<Derived&>(*this); }
    constexpr Derived& operator^=(FlagsBase Other) noexcept { Value ^= Other.Value; return static_cast<Derived&>(*this); }
    constexpr Derived& operator&=(FlagsBase Other) noexcept { Value &= Other.Value; return static_cast<Derived&>(*this); }

    constexpr Derived& operator|=(EnumType Flag) noexcept { Value |= static_cast<Underlying>(Flag); return static_cast<Derived&>(*this); }
    constexpr Derived& operator^=(EnumType Flag) noexcept { Value ^= static_cast<Underlying>(Flag); return static_cast<Derived&>(*this); }
    constexpr Derived& operator&=(EnumType Flag) noexcept { Value &= static_cast<Underlying>(Flag); return static_cast<Derived&>(*this); }

    // ---- 比较 ----

    [[nodiscard]] constexpr bool operator==(FlagsBase Other) const noexcept { return Value == Other.Value; }
    [[nodiscard]] constexpr bool operator!=(FlagsBase Other) const noexcept { return Value != Other.Value; }
    [[nodiscard]] constexpr bool operator==(EnumType Flag) const noexcept { return Value == static_cast<Underlying>(Flag); }
    [[nodiscard]] constexpr bool operator!=(EnumType Flag) const noexcept { return Value != static_cast<Underlying>(Flag); }

    // ---- 查询 ----

    /** @brief 非空判定(等价于 any()), 仅用于布尔上下文. */
    constexpr explicit operator bool() const noexcept { return Value != 0; }

    /**
     * @brief 是否含掩码中的任意一位(any 语义).
     * @param Mask 待查询掩码(可为组合值);
     * @return 与 Mask 存在公共置位时为 true.
     */
    [[nodiscard]] constexpr bool hasAny(EnumType Mask) const noexcept {
        return (Value & static_cast<Underlying>(Mask)) != 0;
    }

    /**
     * @brief 是否包含掩码的全部位(all 语义).
     * @param Mask 待查询掩码(可为组合值);
     * @return 全部置位均存在时为 true; Mask 为 0 时恒为 true.
     */
    [[nodiscard]] constexpr bool hasAll(EnumType Mask) const noexcept {
        return (Value & static_cast<Underlying>(Mask)) == static_cast<Underlying>(Mask);
    }

    /**
     * @brief 置位数统计.
     * @return 置位数量, 范围 [0, 位宽]; 编译为 popcnt/cnt 硬件指令, O(1).
     */
    [[nodiscard]] constexpr uint32_t count() const noexcept {
        return static_cast<uint32_t>(std::popcount(Value));
    }

    /** @brief 是否存在任意置位. */
    [[nodiscard]] constexpr bool any() const noexcept { return Value != 0; }

    /** @brief 是否无任何置位. */
    [[nodiscard]] constexpr bool none() const noexcept { return Value == 0; }

    /**
     * @brief 按位权从低到高遍历每个置位, 逐个回调对应枚举值.
     * @tparam Callback 回调类型(签名: void(EnumType));
     * @param Visitor 回调; 每次携带一个单位置位的枚举值.
     * @note 用 countr_zero(tzcnt/ctz) 定位 + 清最低置位(blsr)推进, 迭代次数
     *       等于置位数而非位宽; 回调不得抛出异常(整体 noexcept).
     */
    template<typename Callback>
    constexpr void forEachSet(Callback&& Visitor) const noexcept
    {
        Underlying Remaining = Value;
        while (Remaining != 0) {
            uint32_t const BitIndex = static_cast<uint32_t>(std::countr_zero(Remaining));
            Visitor(static_cast<EnumType>(Underlying{1} << BitIndex));
            Remaining = static_cast<Underlying>(Remaining & (Remaining - 1));
        }
    }

    // ---- 修改 ----

    /** @brief 置位. */
    constexpr void set(EnumType Mask) noexcept { Value |= static_cast<Underlying>(Mask); }

    /** @brief 清位. */
    constexpr void clear(EnumType Mask) noexcept { Value &= static_cast<Underlying>(~static_cast<Underlying>(Mask)); }

    /**
     * @brief 按条件置位/清位(折叠为掩码运算, 无分支).
     * @param Mask 目标掩码;
     * @param On   true 置位, false 清位.
     */
    constexpr void set(EnumType Mask, bool On) noexcept { On ? set(Mask) : clear(Mask); }
};

/**
 * @brief 枚举位集(默认 Flags 容器).
 * @tparam EnumType 底层枚举(满足 EnumFlag 约束).
 * @note 需要为特定枚举挂载额外接口时, 直接继承
 *       FlagsBase<EnumType, 自定义派生类型> 即可.
 */
template<EnumFlag EnumType>
struct Flags : public FlagsBase<EnumType, Flags<EnumType>> {
    using Base = FlagsBase<EnumType, Flags<EnumType>>;
    using Base::Base;
};

// ---------------------------------------------------------------------------
// 裸枚举与 Flags 混用(左操作数为裸枚举): 直接操作底层掩码,
// 不经临时 Flags 构造; ADL 经右侧 Flags 参数可见.
// ---------------------------------------------------------------------------

/** @brief 枚举 | Flags. */
template<EnumFlag EnumType>
[[nodiscard]] constexpr Flags<EnumType> operator|(EnumType Left, Flags<EnumType> Right) noexcept {
    using Underlying = std::underlying_type_t<EnumType>;
    return Flags<EnumType>(static_cast<Underlying>(Left) | Right.Value);
}

/** @brief 枚举 ^ Flags. */
template<EnumFlag EnumType>
[[nodiscard]] constexpr Flags<EnumType> operator^(EnumType Left, Flags<EnumType> Right) noexcept {
    using Underlying = std::underlying_type_t<EnumType>;
    return Flags<EnumType>(static_cast<Underlying>(Left) ^ Right.Value);
}

/** @brief 枚举 & Flags. */
template<EnumFlag EnumType>
[[nodiscard]] constexpr Flags<EnumType> operator&(EnumType Left, Flags<EnumType> Right) noexcept {
    using Underlying = std::underlying_type_t<EnumType>;
    return Flags<EnumType>(static_cast<Underlying>(Left) & Right.Value);
}

} // namespace infra
