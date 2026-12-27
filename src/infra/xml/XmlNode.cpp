// XmlNode.cpp — 节点视图实现(查找/遍历/修改; pugixml 私有依赖边界).

#include <infra/xml/XmlNode.hpp>

#include <infra/xml/XmlAttribute.hpp>
#include <infra/xml/XmlAttributeRange.hpp>
#include <infra/xml/XmlNodeRange.hpp>
#include <infra/xml/XmlXPathRange.hpp>
#include <infra/xml/impl/XmlImpl.hpp>

namespace infra::xml {

namespace {

/** @brief 包装节点: 空句柄返回空 XmlNode。 */
[[nodiscard]] XmlNode wrapNode(std::shared_ptr<impl::DocumentImpl> const& Owner,
                               pugi::xml_node Node)
{
    if (!Node) {
        return XmlNode{};
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Owner, Node));
}

/** @brief 包装属性: 空句柄返回空 XmlAttribute(记录宿主节点路径供诊断)。 */
[[nodiscard]] XmlAttribute wrapAttribute(std::shared_ptr<impl::DocumentImpl> const& Owner,
                                         pugi::xml_attribute Attr,
                                         pugi::xml_node OwnerNode)
{
    if (!Attr) {
        return XmlAttribute{};
    }
    return XmlAttribute(
        std::make_shared<impl::AttributeImpl>(Owner, Attr, impl::buildNodePath(OwnerNode)));
}

} // namespace

XmlNode& XmlNode::operator=(XmlNode const& Other) noexcept
{
    Impl = Other.Impl;
    return *this;
}

XmlNode& XmlNode::operator=(XmlNode&& Other) noexcept
{
    if (this != &Other) {
        Impl = std::move(Other.Impl);
    }
    return *this;
}

XmlNode::~XmlNode() = default;

XmlNode::XmlNode(std::shared_ptr<impl::NodeImpl> Impl) noexcept : Impl(std::move(Impl)) {}

std::string_view XmlNode::name() const noexcept
{
    if (!Impl) {
        return {};
    }
    return Impl->Node.name();
}

std::string_view XmlNode::text() const noexcept
{
    if (!Impl) {
        return {};
    }
    // 无文本子节点时返回 "" 字面量(静态存储期, 视图安全).
    return Impl->Node.text().as_string("");
}

bool XmlNode::isNull() const noexcept
{
    return !Impl || Impl->Node.empty();
}

std::string XmlNode::path() const
{
    if (!Impl) {
        return {};
    }
    return impl::buildNodePath(Impl->Node);
}

std::optional<XmlNode> XmlNode::findChild(std::string_view Name) const noexcept
{
    if (!Impl) {
        return std::nullopt;
    }
    pugi::xml_node const Found = Impl->Node.child(Name);
    if (!Found) {
        return std::nullopt;
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Impl->Owner, Found));
}

std::optional<XmlNode> XmlNode::findFirstChild() const noexcept
{
    if (!Impl) {
        return std::nullopt;
    }
    pugi::xml_node const Found = Impl->Node.first_child();
    if (!Found) {
        return std::nullopt;
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Impl->Owner, Found));
}

std::optional<XmlNode> XmlNode::findNextSibling(std::string_view Name) const noexcept
{
    if (!Impl) {
        return std::nullopt;
    }
    pugi::xml_node const Next = Name.empty() ? Impl->Node.next_sibling()
                                             : Impl->Node.next_sibling(Name);
    if (!Next) {
        return std::nullopt;
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Impl->Owner, Next));
}

std::optional<XmlNode> XmlNode::findParent() const noexcept
{
    if (!Impl) {
        return std::nullopt;
    }
    pugi::xml_node const Parent = Impl->Node.parent();
    if (!Parent) {
        return std::nullopt;
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Impl->Owner, Parent));
}

std::optional<XmlAttribute> XmlNode::findAttribute(std::string_view Name) const noexcept
{
    if (!Impl) {
        return std::nullopt;
    }
    pugi::xml_attribute const Found = Impl->Node.attribute(Name);
    if (!Found) {
        return std::nullopt;
    }
    return wrapAttribute(Impl->Owner, Found, Impl->Node);
}

XmlNodeRange XmlNode::children(std::string_view Name) const
{
    if (!Impl) {
        return XmlNodeRange{};
    }
    return XmlNodeRange(std::make_shared<impl::NodeRangeImpl>(Impl->Owner, Impl->Node,
                                                              std::string(Name)));
}

XmlAttributeRange XmlNode::attributes() const
{
    if (!Impl) {
        return XmlAttributeRange{};
    }
    return XmlAttributeRange(std::make_shared<impl::AttributeRangeImpl>(Impl->Owner,
                                                                        Impl->Node));
}

std::expected<XmlXPathRange, XmlError> XmlNode::xpath(std::string_view Query) const
{
    if (!Impl) {
        // 与 pugi 语义一致: 空上下文求值得到空结果集.
        return XmlXPathRange{};
    }
    try {
        std::string const QueryCopy(Query);
        pugi::xpath_node_set Nodes = Impl->Node.select_nodes(QueryCopy.c_str());
        return XmlXPathRange(
            std::make_shared<impl::XPathRangeImpl>(Impl->Owner, std::move(Nodes)));
    } catch (pugi::xpath_exception const& Exception) {
        return std::unexpected(makeXmlError(
            "xpath query '" + std::string(Query) + "' failed on "
                + impl::buildNodePath(Impl->Node) + ": " + Exception.what(),
            Impl->Owner->SourceName));
    }
}

XmlNode XmlNode::appendChild(std::string_view Name)
{
    if (!Impl) {
        return XmlNode{};
    }
    return wrapNode(Impl->Owner, Impl->Node.append_child(Name));
}

XmlAttribute XmlNode::appendAttribute(std::string_view Name)
{
    if (!Impl) {
        return XmlAttribute{};
    }
    return wrapAttribute(Impl->Owner, Impl->Node.append_attribute(Name), Impl->Node);
}

void XmlNode::setText(std::string_view Text)
{
    if (!Impl) {
        return;
    }
    Impl->Node.text().set(Text);
}

XmlAttribute XmlNode::setAttribute(std::string_view Name, std::string_view Value)
{
    if (!Impl) {
        return XmlAttribute{};
    }
    pugi::xml_attribute Attr = Impl->Node.attribute(Name);
    if (!Attr) {
        Attr = Impl->Node.append_attribute(Name);
    }
    if (!Attr) {
        return XmlAttribute{};
    }
    Attr.set_value(Value);
    return wrapAttribute(Impl->Owner, Attr, Impl->Node);
}

} // namespace infra::xml
