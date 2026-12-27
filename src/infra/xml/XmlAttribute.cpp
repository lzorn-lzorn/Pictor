// XmlAttribute.cpp — 属性视图实现 + 严格类型转换(pugixml 私有依赖边界).

#include <infra/xml/XmlAttribute.hpp>

#include <infra/xml/impl/XmlImpl.hpp>

#include <charconv>
#include <system_error>

namespace infra::xml {

namespace {

/** @brief ASCII 大小写不敏感相等(asBool 用; 仅处理 ASCII 字母)。 */
[[nodiscard]] bool equalsIgnoreCase(std::string_view Left, std::string_view Right) noexcept
{
    if (Left.size() != Right.size()) {
        return false;
    }
    for (size_t Index = 0; Index < Left.size(); ++Index) {
        char const L = Left[Index] >= 'A' && Left[Index] <= 'Z'
                           ? static_cast<char>(Left[Index] + ('a' - 'A'))
                           : Left[Index];
        char const R = Right[Index] >= 'A' && Right[Index] <= 'Z'
                           ? static_cast<char>(Right[Index] + ('a' - 'A'))
                           : Right[Index];
        if (L != R) {
            return false;
        }
    }
    return true;
}

/** @brief 构造带上下文的转换错误(属性完整路径 + 原始值)。 */
[[nodiscard]] XmlError makeConversionError(impl::AttributeImpl const& Attr,
                                           std::string_view Type,
                                           std::string_view Value)
{
    std::string_view const Name = Attr.Attr.name();
    return makeXmlError("attribute '" + std::string(Name) + "' at " + Attr.NodePath + "/"
                            + std::string(Name) + ": cannot parse '" + std::string(Value)
                            + "' as " + std::string(Type),
                        Attr.Owner->SourceName);
}

} // namespace

XmlAttribute& XmlAttribute::operator=(XmlAttribute const& Other) noexcept
{
    Impl = Other.Impl;
    return *this;
}

XmlAttribute& XmlAttribute::operator=(XmlAttribute&& Other) noexcept
{
    if (this != &Other) {
        Impl = std::move(Other.Impl);
    }
    return *this;
}

XmlAttribute::~XmlAttribute() = default;

XmlAttribute::XmlAttribute(std::shared_ptr<impl::AttributeImpl> Impl) noexcept
    : Impl(std::move(Impl))
{
}

std::string_view XmlAttribute::name() const noexcept
{
    if (!Impl) {
        return {};
    }
    return Impl->Attr.name();
}

std::string_view XmlAttribute::value() const noexcept
{
    if (!Impl) {
        return {};
    }
    return Impl->Attr.value();
}

bool XmlAttribute::isNull() const noexcept
{
    return !Impl || Impl->Attr.empty();
}

void XmlAttribute::setValue(std::string_view Value)
{
    if (!Impl) {
        return;
    }
    Impl->Attr.set_value(Value);
}

std::string XmlAttribute::asString() const
{
    if (!Impl) {
        return {};
    }
    return Impl->Attr.value();
}

std::expected<int64_t, XmlError> XmlAttribute::asInt64() const
{
    if (!Impl) {
        return std::unexpected(makeXmlError("attribute is null"));
    }
    std::string_view const Value = Impl->Attr.value();
    int64_t Result = 0;
    char const* const Begin = Value.data();
    char const* const End = Begin + Value.size();
    auto const [Ptr, Ec] = std::from_chars(Begin, End, Result);
    if (Ec != std::errc{} || Ptr != End) {
        return std::unexpected(makeConversionError(*Impl, "int64", Value));
    }
    return Result;
}

std::expected<double, XmlError> XmlAttribute::asDouble() const
{
    if (!Impl) {
        return std::unexpected(makeXmlError("attribute is null"));
    }
    std::string_view const Value = Impl->Attr.value();
    double Result = 0.0;
    char const* const Begin = Value.data();
    char const* const End = Begin + Value.size();
    auto const [Ptr, Ec] = std::from_chars(Begin, End, Result);
    if (Ec != std::errc{} || Ptr != End) {
        return std::unexpected(makeConversionError(*Impl, "double", Value));
    }
    return Result;
}

std::expected<bool, XmlError> XmlAttribute::asBool() const
{
    if (!Impl) {
        return std::unexpected(makeXmlError("attribute is null"));
    }
    std::string_view const Value = Impl->Attr.value();
    if (Value == "1" || equalsIgnoreCase(Value, "true") || equalsIgnoreCase(Value, "yes")) {
        return true;
    }
    if (Value == "0" || equalsIgnoreCase(Value, "false") || equalsIgnoreCase(Value, "no")) {
        return false;
    }
    return std::unexpected(makeConversionError(*Impl, "bool", Value));
}

} // namespace infra::xml
