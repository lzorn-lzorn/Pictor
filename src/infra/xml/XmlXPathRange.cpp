// XmlXPathRange.cpp — XPath 结果范围与随机访问迭代器实现(pugixml 私有依赖边界).

#include <infra/xml/XmlXPathRange.hpp>

#include <infra/xml/XmlNode.hpp>
#include <infra/xml/impl/XmlImpl.hpp>

namespace infra::xml {

// ---- XmlXPathRange ----

XmlXPathRange& XmlXPathRange::operator=(XmlXPathRange const& Other) noexcept
{
    Impl = Other.Impl;
    return *this;
}

XmlXPathRange& XmlXPathRange::operator=(XmlXPathRange&& Other) noexcept
{
    if (this != &Other) {
        Impl = std::move(Other.Impl);
    }
    return *this;
}

XmlXPathRange::~XmlXPathRange() = default;

XmlXPathRange::XmlXPathRange(std::shared_ptr<impl::XPathRangeImpl> Impl) noexcept
    : Impl(std::move(Impl))
{
}

XmlXPathRange::Iterator XmlXPathRange::begin() const noexcept
{
    return Iterator(Impl, 0);
}

XmlXPathRange::Iterator XmlXPathRange::end() const noexcept
{
    return Iterator(Impl, Impl ? Impl->Nodes.size() : 0);
}

size_t XmlXPathRange::size() const noexcept
{
    return Impl ? Impl->Nodes.size() : 0;
}

bool XmlXPathRange::empty() const noexcept
{
    return size() == 0;
}

XmlNode XmlXPathRange::operator[](size_t Index) const
{
    if (!Impl || Index >= Impl->Nodes.size()) {
        return XmlNode{};
    }
    pugi::xpath_node const& ResultNode = Impl->Nodes[Index];
    if (!ResultNode.node()) {
        return XmlNode{};
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Impl->Owner, ResultNode.node()));
}

// ---- XmlXPathRange::Iterator ----

XmlXPathRange::Iterator& XmlXPathRange::Iterator::operator=(
    XmlXPathRange::Iterator const& Other) noexcept
{
    Range = Other.Range;
    Index = Other.Index;
    return *this;
}

XmlXPathRange::Iterator& XmlXPathRange::Iterator::operator=(
    XmlXPathRange::Iterator&& Other) noexcept
{
    if (this != &Other) {
        Range = std::move(Other.Range);
        Index = Other.Index;
    }
    return *this;
}

XmlXPathRange::Iterator::~Iterator() = default;

XmlXPathRange::Iterator::Iterator(std::shared_ptr<impl::XPathRangeImpl> Range,
                                  size_t Index) noexcept
    : Range(std::move(Range)), Index(Index)
{
}

XmlNode XmlXPathRange::Iterator::operator*() const
{
    if (!Range || Index >= Range->Nodes.size()) {
        return XmlNode{};
    }
    pugi::xpath_node const& ResultNode = Range->Nodes[Index];
    if (!ResultNode.node()) {
        return XmlNode{};
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Range->Owner, ResultNode.node()));
}

XmlNode XmlXPathRange::Iterator::operator[](difference_type N) const
{
    return *(*this + N);
}

XmlXPathRange::Iterator& XmlXPathRange::Iterator::operator++() noexcept
{
    ++Index;
    return *this;
}

XmlXPathRange::Iterator XmlXPathRange::Iterator::operator++(int) noexcept
{
    Iterator Copy(*this);
    ++(*this);
    return Copy;
}

XmlXPathRange::Iterator& XmlXPathRange::Iterator::operator--() noexcept
{
    --Index;
    return *this;
}

XmlXPathRange::Iterator XmlXPathRange::Iterator::operator--(int) noexcept
{
    Iterator Copy(*this);
    --(*this);
    return Copy;
}

XmlXPathRange::Iterator& XmlXPathRange::Iterator::operator+=(difference_type N) noexcept
{
    Index = static_cast<size_t>(static_cast<difference_type>(Index) + N);
    return *this;
}

XmlXPathRange::Iterator& XmlXPathRange::Iterator::operator-=(difference_type N) noexcept
{
    Index = static_cast<size_t>(static_cast<difference_type>(Index) - N);
    return *this;
}

} // namespace infra::xml
