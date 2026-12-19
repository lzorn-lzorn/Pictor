// StringId.hpp — 驻留字符串句柄(引擎无关版).
//
// 语义对齐 infra::InternedString 与设计文档 §2.1 UiId:
//   4 字节(24 位槽 + 8 位代次), 比较/哈希退化为整数操作;
//   raw == 0 保留为无效值; 代次检测表重建后的悬垂句柄.
//
// 进程级驻留表 Intern(StringView) 仅限主线程使用(UI 数据禁锢 §15.3);
// 需要独立作用域的表(序列化/资产)使用 InternTable 实例.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace caelum {

class InternTable;

class StringId
{
public:
    constexpr StringId() noexcept = default;

    [[nodiscard]] constexpr bool Valid() const noexcept { return Raw != 0; }
    [[nodiscard]] constexpr std::uint32_t Slot() const noexcept { return Raw & 0x00FFFFFFu; }
    [[nodiscard]] constexpr std::uint8_t Generation() const noexcept
    {
        return static_cast<std::uint8_t>(Raw >> 24);
    }
    [[nodiscard]] constexpr std::uint32_t RawValue() const noexcept { return Raw; }

    friend constexpr bool operator==(StringId L, StringId R) noexcept { return L.Raw == R.Raw; }
    friend constexpr bool operator!=(StringId L, StringId R) noexcept { return L.Raw != R.Raw; }
    friend constexpr bool operator<(StringId L, StringId R) noexcept { return L.Raw < R.Raw; }

private:
    friend class InternTable;
    constexpr explicit StringId(std::uint32_t RawValue) noexcept : Raw(RawValue) {}

    std::uint32_t Raw{0};
};

// 独立作用域的驻留表(序列化/资产管线).
class InternTable
{
public:
    InternTable() = default;
    InternTable(InternTable const&) = delete;
    InternTable& operator=(InternTable const&) = delete;

    // 返回驻留句柄; 不存在的字符串插入(仅在主线程使用).
    StringId Intern(std::string_view Text);

    // 解析句柄; 句柄代次不匹配返回空串.
    [[nodiscard]] std::string_view Resolve(StringId Id) const noexcept;

    // 清空(句柄代次 +1, 旧句柄全部失效).
    void Clear() noexcept;

    [[nodiscard]] std::size_t Size() const noexcept { return Strings.size(); }

private:
    // 键必须拥有字符串内容(string_view 指向 Strings 会在扩容后悬垂, 破坏去重确定性).
    std::vector<std::string> Strings;
    std::unordered_map<std::string, std::uint32_t> Lookup;
    std::uint8_t Generation{1};
};

// 进程级驻留(控件 id/事件引用/调试; 主线程专用).
StringId Intern(std::string_view Text);

// 调试/错误报告用: 解析进程级句柄.
std::string_view Resolve(StringId Id) noexcept;

} // namespace caelum

// 哈希支持(驻留句柄作无序容器键).
namespace std {
template<>
struct hash<caelum::StringId>
{
    std::size_t operator()(caelum::StringId Id) const noexcept
    {
        return std::hash<std::uint32_t>{}(Id.RawValue());
    }
};
} // namespace std
