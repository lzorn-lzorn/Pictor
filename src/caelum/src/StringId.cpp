#include <caelum/Core/StringId.hpp>

#include <caelum/Core/Error.hpp>

#include <unordered_map>
#include <vector>

namespace caelum {

StringId InternTable::Intern(std::string_view Text)
{
    if (auto It = Lookup.find(std::string(Text)); It != Lookup.end())
    {
        return StringId((static_cast<std::uint32_t>(Generation) << 24) | It->second);
    }
    if (Strings.size() >= 0x00FFFFFFu)
    {
        ThrowLogicError("InternTable slot exhausted");
    }
    const std::uint32_t Slot = static_cast<std::uint32_t>(Strings.size());
    Strings.emplace_back(Text);
    Lookup.emplace(Strings.back(), Slot);   // 拥有键: 扩容安全
    return StringId((static_cast<std::uint32_t>(Generation) << 24) | Slot);
}

std::string_view InternTable::Resolve(StringId Id) const noexcept
{
    if (!Id.Valid() || Id.Generation() != Generation || Id.Slot() >= Strings.size())
    {
        return {};
    }
    return Strings[Id.Slot()];
}

void InternTable::Clear() noexcept
{
    Strings.clear();
    Lookup.clear();
    ++Generation;   // 旧句柄全部失效
    if (Generation == 0)
    {
        Generation = 1;
    }
}

namespace {
InternTable& GlobalTable()
{
    static InternTable Table;   // 进程级, 主线程专用
    return Table;
}
} // namespace

StringId Intern(std::string_view Text)
{
    return GlobalTable().Intern(Text);
}

std::string_view Resolve(StringId Id) noexcept
{
    return GlobalTable().Resolve(Id);
}

} // namespace caelum
