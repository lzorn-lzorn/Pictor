// XmlAttributeRange.cpp — 属性范围与双向迭代器实现(pugixml 私有依赖边界).

#include <infra/xml/XmlAttributeRange.hpp>

#include <infra/xml/XmlAttribute.hpp>
#include <infra/xml/impl/XmlImpl.hpp>

namespace infra::xml {

// ---- XmlAttributeRange ----

XmlAttributeRange& XmlAttributeRange::operator=(XmlAttributeRange const& Other) noexcept
{
    Impl = Other.Impl;
    return *this;
}

XmlAttributeRange& XmlAttributeRange::operator=(XmlAttributeRange&& Other) noexcept
{
    if (this != &Other) {
        Impl = std::move(Other.Impl);
    }
    return *this;
}

XmlAttributeRange::~XmlAttributeRange() = default;

XmlAttributeRange::XmlAttributeRange(std::shared_ptr<impl::AttributeRangeImpl> Impl) noexcept
    : Impl(std::move(Impl))
{
}

XmlAttributeRange::Iterator XmlAttributeRange::begin() const
{
    if (!Impl) {
        return Iterator{};
    }
    pugi::xml_attribute const First = Impl->Root.first_attribute();
    if (!First) {
        return Iterator(Impl, nullptr);
    }
    return Iterator(Impl, std::make_shared<impl::AttributeImpl>(Impl->Owner, First,
                                                                impl::buildNodePath(Impl->Root)));
}

XmlAttributeRange::Iterator XmlAttributeRange::end() const noexcept
{
    return Iterator(Impl, nullptr);
}

size_t XmlAttributeRange::size() const
{
    if (!Impl) {
        return 0;
    }
    size_t Count = 0;
    for (pugi::xml_attribute Attr = Impl->Root.first_attribute(); Attr;
         Attr = Attr.next_attribute()) {
        ++Count;
    }
    return Count;
}

bool XmlAttributeRange::empty() const noexcept
{
    return !Impl || !Impl->Root.first_attribute();
}

XmlAttribute XmlAttributeRange::operator[](size_t Index) const
{
    if (!Impl) {
        return XmlAttribute{};
    }
    pugi::xml_attribute Current = Impl->Root.first_attribute();
    for (size_t Seen = 0; Seen < Index && Current; ++Seen) {
        Current = Current.next_attribute();
    }
    if (!Current) {
        return XmlAttribute{};
    }
    return XmlAttribute(std::make_shared<impl::AttributeImpl>(Impl->Owner, Current,
                                                              impl::buildNodePath(Impl->Root)));
}

// ---- XmlAttributeRange::Iterator ----

XmlAttributeRange::Iterator& XmlAttributeRange::Iterator::operator=(
    XmlAttributeRange::Iterator const& Other) noexcept
{
    Range = Other.Range;
    Current = Other.Current;
    return *this;
}

XmlAttributeRange::Iterator& XmlAttributeRange::Iterator::operator=(
    XmlAttributeRange::Iterator&& Other) noexcept
{
    if (this != &Other) {
        Range = std::move(Other.Range);
        Current = std::move(Other.Current);
    }
    return *this;
}

XmlAttributeRange::Iterator::~Iterator() = default;

XmlAttributeRange::Iterator::Iterator(std::shared_ptr<impl::AttributeRangeImpl> Range,
                                      std::shared_ptr<impl::AttributeImpl> Current)
    : Range(std::move(Range)), Current(std::move(Current))
{
}

XmlAttribute XmlAttributeRange::Iterator::operator*() const
{
    return XmlAttribute(Current);
}

XmlAttributeRange::Iterator& XmlAttributeRange::Iterator::operator++()
{
    if (!Current) {
        return *this;
    }
    pugi::xml_attribute const Next = Current->Attr.next_attribute();
    if (Next) {
        Current = std::make_shared<impl::AttributeImpl>(Range->Owner, Next,
                                                        Current->NodePath);
    } else {
        Current.reset();
    }
    return *this;
}

XmlAttributeRange::Iterator XmlAttributeRange::Iterator::operator++(int)
{
    Iterator Copy(*this);
    ++(*this);
    return Copy;
}

XmlAttributeRange::Iterator& XmlAttributeRange::Iterator::operator--()
{
    if (!Range) {
        return *this;   // 默认构造哨兵: 无范围上下文, 保持不动
    }
    if (!Current) {
        // 从末端回退: 定位最后一个属性(O(1))
        pugi::xml_attribute const Last = Range->Root.last_attribute();
        if (Last) {
            Current = std::make_shared<impl::AttributeImpl>(Range->Owner, Last,
                                                            impl::buildNodePath(Range->Root));
        }
        return *this;
    }
    pugi::xml_attribute const Prev = Current->Attr.previous_attribute();
    if (Prev) {
        Current = std::make_shared<impl::AttributeImpl>(Range->Owner, Prev,
                                                        Current->NodePath);
    } else {
        Current.reset();
    }
    return *this;
}

XmlAttributeRange::Iterator XmlAttributeRange::Iterator::operator--(int)
{
    Iterator Copy(*this);
    --(*this);
    return Copy;
}

bool XmlAttributeRange::Iterator::operator==(XmlAttributeRange::Iterator const& Other) const noexcept
{
    if (!Current || !Other.Current) {
        return Current == Other.Current;
    }
    return Current->Attr == Other.Current->Attr;
}

} // namespace infra::xml
