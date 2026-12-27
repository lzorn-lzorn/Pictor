// XmlNodeRange.cpp — 子节点范围与双向迭代器实现(pugixml 私有依赖边界).

#include <infra/xml/XmlNodeRange.hpp>

#include <infra/xml/XmlNode.hpp>
#include <infra/xml/impl/XmlImpl.hpp>

namespace infra::xml {

namespace {

/** @brief 前进到下一个匹配过滤名的兄弟(无过滤名时即 next_sibling)。 */
void advanceToMatch(pugi::xml_node& Current, std::string const& NameFilter)
{
    Current = Current.next_sibling();
    while (Current && !NameFilter.empty() && Current.name() != NameFilter) {
        Current = Current.next_sibling();
    }
}

/** @brief 回退到上一个匹配过滤名的兄弟(无过滤名时即 previous_sibling)。 */
void retreatToMatch(pugi::xml_node& Current, std::string const& NameFilter)
{
    Current = Current.previous_sibling();
    while (Current && !NameFilter.empty() && Current.name() != NameFilter) {
        Current = Current.previous_sibling();
    }
}

/** @brief 首个匹配过滤名的子节点(不存在返回空句柄)。 */
[[nodiscard]] pugi::xml_node firstMatch(pugi::xml_node const& Root,
                                        std::string const& NameFilter)
{
    pugi::xml_node Current = Root.first_child();
    while (Current && !NameFilter.empty() && Current.name() != NameFilter) {
        Current = Current.next_sibling();
    }
    return Current;
}

/** @brief 最后一个匹配过滤名的子节点(不存在返回空句柄)。 */
[[nodiscard]] pugi::xml_node lastMatch(pugi::xml_node const& Root,
                                       std::string const& NameFilter)
{
    pugi::xml_node Last;
    pugi::xml_node Current = firstMatch(Root, NameFilter);
    while (Current) {
        Last = Current;
        advanceToMatch(Current, NameFilter);
    }
    return Last;
}

} // namespace

// ---- XmlNodeRange ----

XmlNodeRange& XmlNodeRange::operator=(XmlNodeRange const& Other) noexcept
{
    Impl = Other.Impl;
    return *this;
}

XmlNodeRange& XmlNodeRange::operator=(XmlNodeRange&& Other) noexcept
{
    if (this != &Other) {
        Impl = std::move(Other.Impl);
    }
    return *this;
}

XmlNodeRange::~XmlNodeRange() = default;

XmlNodeRange::XmlNodeRange(std::shared_ptr<impl::NodeRangeImpl> Impl) noexcept
    : Impl(std::move(Impl))
{
}

XmlNodeRange::Iterator XmlNodeRange::begin() const
{
    if (!Impl) {
        return Iterator{};
    }
    pugi::xml_node const First = firstMatch(Impl->Root, Impl->NameFilter);
    if (!First) {
        return Iterator(Impl, nullptr);
    }
    return Iterator(Impl, std::make_shared<impl::NodeImpl>(Impl->Owner, First));
}

XmlNodeRange::Iterator XmlNodeRange::end() const noexcept
{
    return Iterator(Impl, nullptr);
}

size_t XmlNodeRange::size() const
{
    if (!Impl) {
        return 0;
    }
    size_t Count = 0;
    pugi::xml_node Current = firstMatch(Impl->Root, Impl->NameFilter);
    while (Current) {
        ++Count;
        advanceToMatch(Current, Impl->NameFilter);
    }
    return Count;
}

bool XmlNodeRange::empty() const noexcept
{
    if (!Impl) {
        return true;
    }
    return !firstMatch(Impl->Root, Impl->NameFilter);
}

XmlNode XmlNodeRange::operator[](size_t Index) const
{
    if (!Impl) {
        return XmlNode{};
    }
    pugi::xml_node Current = firstMatch(Impl->Root, Impl->NameFilter);
    for (size_t Seen = 0; Seen < Index && Current; ++Seen) {
        advanceToMatch(Current, Impl->NameFilter);
    }
    if (!Current) {
        return XmlNode{};
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Impl->Owner, Current));
}

// ---- XmlNodeRange::Iterator ----

XmlNodeRange::Iterator& XmlNodeRange::Iterator::operator=(
    XmlNodeRange::Iterator const& Other) noexcept
{
    Range = Other.Range;
    Current = Other.Current;
    return *this;
}

XmlNodeRange::Iterator& XmlNodeRange::Iterator::operator=(
    XmlNodeRange::Iterator&& Other) noexcept
{
    if (this != &Other) {
        Range = std::move(Other.Range);
        Current = std::move(Other.Current);
    }
    return *this;
}

XmlNodeRange::Iterator::~Iterator() = default;

XmlNodeRange::Iterator::Iterator(std::shared_ptr<impl::NodeRangeImpl> Range,
                                 std::shared_ptr<impl::NodeImpl> Current)
    : Range(std::move(Range)), Current(std::move(Current))
{
}

XmlNode XmlNodeRange::Iterator::operator*() const
{
    return XmlNode(Current);
}

XmlNodeRange::Iterator& XmlNodeRange::Iterator::operator++()
{
    if (!Current) {
        return *this;
    }
    pugi::xml_node Next = Current->Node;
    advanceToMatch(Next, Range->NameFilter);
    if (Next) {
        Current = std::make_shared<impl::NodeImpl>(Range->Owner, Next);
    } else {
        Current.reset();
    }
    return *this;
}

XmlNodeRange::Iterator XmlNodeRange::Iterator::operator++(int)
{
    Iterator Copy(*this);
    ++(*this);
    return Copy;
}

XmlNodeRange::Iterator& XmlNodeRange::Iterator::operator--()
{
    if (!Range) {
        return *this;   // 默认构造哨兵: 无范围上下文, 保持不动
    }
    if (!Current) {
        // 从末端回退: 定位最后一个匹配子节点(O(n))
        pugi::xml_node const Last = lastMatch(Range->Root, Range->NameFilter);
        if (Last) {
            Current = std::make_shared<impl::NodeImpl>(Range->Owner, Last);
        }
        return *this;
    }
    pugi::xml_node Prev = Current->Node;
    retreatToMatch(Prev, Range->NameFilter);
    if (Prev) {
        Current = std::make_shared<impl::NodeImpl>(Range->Owner, Prev);
    } else {
        Current.reset();
    }
    return *this;
}

XmlNodeRange::Iterator XmlNodeRange::Iterator::operator--(int)
{
    Iterator Copy(*this);
    --(*this);
    return Copy;
}

bool XmlNodeRange::Iterator::operator==(XmlNodeRange::Iterator const& Other) const noexcept
{
    if (!Current || !Other.Current) {
        return Current == Other.Current;
    }
    return Current->Node == Other.Current->Node;
}

} // namespace infra::xml
