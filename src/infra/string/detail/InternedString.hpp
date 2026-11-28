//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_INTERNEDSTRING_HPP
#define PICTOR_INFRA_INTERNEDSTRING_HPP

/**
 * @file InternedString.hpp
 * @brief 驻留字符串句柄: 4 字节(24 位槽 + 8 位代次), 比较 = 整数比较。
 *
 * 驻留收益: 相等比较与哈希退化为索引/整数操作, 字典键/属性名/骨骼名等场景显著。
 * generation(代次)用于检测表重建(load)后的悬垂句柄: 句柄代次与当前表代次
 * 不一致时视为无效。raw == 0 保留为无效值。
 * 与字符串内容的互转必须显式经 InternTable(隐藏一次哈希查找是陷阱)。
 */

#include <cstddef>
#include <cstdint>
#include <functional>

#include <infra/common/VersionCompatibility.hpp>

namespace infra{
/**
 * @brief 驻留字符串句柄(不可变, 值语义)
 */
class InternedString {
public:
    /** @brief 无效句柄(raw == 0 保留) */
    InternedString() noexcept : Raw(0) {
    }

    /**
     * @param Raw 原始编码值(由 InternTable 生成; 不建议直接构造)
     */
    explicit InternedString(std::uint32_t Raw) noexcept : Raw(Raw) {
    }

    NODISCARD bool isValid() const noexcept {
        return Raw != 0;
    }

    NODISCARD std::uint32_t slot() const noexcept {
        return Raw & 0x00FFFFFFu;
    }

    NODISCARD std::uint8_t generation() const noexcept {
        return static_cast<std::uint8_t>(Raw >> 24);
    }

    /** @return 原始编码值(哈希/序列化用) */
    NODISCARD std::uint32_t rawValue() const noexcept {
        return Raw;
    }

    friend bool operator==(InternedString L, InternedString R) noexcept {
        return L.Raw == R.Raw;
    }

    friend bool operator!=(InternedString L, InternedString R) noexcept {
        return L.Raw != R.Raw;
    }

    friend bool operator<(InternedString L, InternedString R) noexcept {
        return L.Raw < R.Raw;
    }

    friend bool operator<=(InternedString L, InternedString R) noexcept {
        return L.Raw <= R.Raw;
    }

    friend bool operator>(InternedString L, InternedString R) noexcept {
        return L.Raw > R.Raw;
    }

    friend bool operator>=(InternedString L, InternedString R) noexcept {
        return L.Raw >= R.Raw;
    }

private:
    std::uint32_t Raw;
};

namespace string_detail{
/** @brief 组装句柄编码(槽 + 代次) */
inline InternedString makeInternedString(std::uint32_t Slot, std::uint8_t Generation) noexcept {
    return InternedString((static_cast<std::uint32_t>(Generation) << 24) | (Slot & 0x00FFFFFFu));
}
} // namespace string_detail
} // namespace infra

namespace std{
/**
 * @brief std::hash 特化: 哈希即索引, 查找零哈希计算
 */
template<>
struct hash<infra::InternedString> {
    std::size_t operator()(infra::InternedString S) const noexcept {
        return static_cast<std::size_t>(S.rawValue());
    }
};
} // namespace std

#endif //PICTOR_INFRA_INTERNEDSTRING_HPP
