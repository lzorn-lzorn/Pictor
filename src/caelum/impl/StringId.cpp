#include <caelum/StringId.hpp>

#include <caelum/Error.hpp>

#include <unordered_map>
#include <vector>

namespace caelum {

StringId InternTable::intern(std::string_view Text)
{
    if (auto It = Lookup.find(std::string(Text)); It != Lookup.end())
    {
        return StringId((static_cast<uint32_t>(Generation) << 24) | It->second);
    }
    if (Strings.size() >= 0x00FFFFFFu)
    {
        throwLogicError("InternTable slot exhausted");
    }
    const uint32_t Slot = static_cast<uint32_t>(Strings.size());
    Strings.emplace_back(Text);
    Lookup.emplace(Strings.back(), Slot);   // 拥有键: 扩容安全
    return StringId((static_cast<uint32_t>(Generation) << 24) | Slot);
}

std::string_view InternTable::resolve(StringId Id) const noexcept
{
    if (!Id.isValid() || Id.generation() != Generation || Id.slot() >= Strings.size())
    {
        return {};
    }
    return Strings[Id.slot()];
}

void InternTable::clear() noexcept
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

StringId intern(std::string_view Text)
{
    return GlobalTable().intern(Text);
}

std::string_view resolve(StringId Id) noexcept
{
    return GlobalTable().resolve(Id);
}

} // namespace caelum
