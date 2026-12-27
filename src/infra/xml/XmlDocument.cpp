// XmlDocument.cpp — 文档容器实现(加载/保存/序列化; pugixml 私有依赖边界).

#include <infra/xml/XmlDocument.hpp>

#include <infra/xml/XmlNode.hpp>
#include <infra/xml/impl/XmlImpl.hpp>

namespace infra::xml {

namespace {

/** @brief pugi 写出目标: 追加到 std::string(toText 用)。 */
struct StringWriter final : pugi::xml_writer {
    std::string Result;

    void write(void const* Data, size_t Size) override
    {
        Result.append(static_cast<char const*>(Data), Size);
    }
};

} // namespace

XmlDocument::XmlDocument(XmlDocument&& Other) noexcept : Impl(std::move(Other.Impl)) {}

XmlDocument& XmlDocument::operator=(XmlDocument&& Other) noexcept
{
    if (this != &Other) {
        Impl = std::move(Other.Impl);
    }
    return *this;
}

XmlDocument::~XmlDocument() = default;

XmlDocument::XmlDocument(std::shared_ptr<impl::DocumentImpl> Impl) noexcept
    : Impl(std::move(Impl))
{
}

std::expected<XmlDocument, XmlError> XmlDocument::loadFromFile(std::string_view Path)
{
    auto DocImpl = std::make_shared<impl::DocumentImpl>();
    DocImpl->SourceName = std::string(Path);
    std::string const PathCopy(Path);
    pugi::xml_parse_result const Result = DocImpl->Doc.load_file(PathCopy.c_str());
    if (!Result) {
        return std::unexpected(makeXmlError(
            "failed to load XML from '" + PathCopy + "': " + Result.description()
                + " at offset " + std::to_string(Result.offset),
            PathCopy));
    }
    return XmlDocument(std::move(DocImpl));
}

std::expected<XmlDocument, XmlError> XmlDocument::loadFromMemory(std::span<char const> Bytes)
{
    auto DocImpl = std::make_shared<impl::DocumentImpl>();
    DocImpl->SourceName = "<memory>";
    // 空缓冲传非空指针 + 0 长度: pugi 解析结果统一为"无文档元素"错误.
    char const* const Data = Bytes.empty() ? "" : Bytes.data();
    pugi::xml_parse_result const Result = DocImpl->Doc.load_buffer(Data, Bytes.size());
    if (!Result) {
        return std::unexpected(makeXmlError(
            "failed to parse XML from <memory>: " + std::string(Result.description())
                + " at offset " + std::to_string(Result.offset)));
    }
    return XmlDocument(std::move(DocImpl));
}

std::expected<XmlDocument, XmlError> XmlDocument::loadFromMemory(std::string_view Text)
{
    return loadFromMemory(std::span<char const>(Text.data(), Text.size()));
}

XmlNode XmlDocument::root() const
{
    if (!Impl) {
        return XmlNode{};
    }
    return XmlNode(std::make_shared<impl::NodeImpl>(Impl, Impl->Doc.document_element()));
}

std::expected<void, XmlError> XmlDocument::saveToFile(std::string_view Path) const
{
    if (!Impl) {
        return std::unexpected(makeXmlError("saveToFile() called on a null document",
                                            std::string(Path)));
    }
    std::string const PathCopy(Path);
    if (!Impl->Doc.save_file(PathCopy.c_str())) {
        return std::unexpected(makeXmlError("failed to save XML to '" + PathCopy + "'",
                                            PathCopy));
    }
    return {};
}

std::expected<std::string, XmlError> XmlDocument::toText() const
{
    if (!Impl) {
        return std::unexpected(makeXmlError("toText() called on a null document"));
    }
    StringWriter Writer;
    Impl->Doc.save(Writer);
    return std::move(Writer.Result);
}

} // namespace infra::xml
