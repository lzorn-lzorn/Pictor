#pragma once
// ============================================================================
// XmlDocument.hpp — XML 文档容器(infra/xml 模块)
// ============================================================================
//
// [定位]
//   infra/xml 是 pugixml 之上的现代 C++20/23 封装: 公共头不暴露任何
//   pugixml 类型(PRIVATE 依赖), 错误统一经 std::expected<T, XmlError>
//   报告。本模块只提供 DOM 读写能力, 与资产管线(infra/asset)无耦合,
//   供后续自定义 XML 导入器直接使用。
//
// [所有权]
//   XmlDocument 为 move-only 容器, 内部持 std::shared_ptr<DocumentImpl>
//   (DocumentImpl 定义于私有头 impl/XmlImpl.hpp)。由文档派生的 XmlNode /
//   XmlAttribute / 范围对象共享同一 DocumentImpl —— 文档对象析构后,
//   已取出的视图仍保持有效(共享所有权, 不悬垂)。
//
// [线程契约]
//   同一文档的修改是单线程的; 多线程只读共享允许(见 impl/XmlImpl.hpp)。
//
// [错误语义]
//   load* 失败(文件不存在 / IO 错误 / XML 语法错误)返回 XmlError, 其中
//   Location 为文件路径(内存解析为空), Message 含 pugi 诊断与字节偏移。

#include <infra/common/Export.hpp>

#include <infra/xml/XmlError.hpp>

#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace infra::xml {

namespace impl {
struct DocumentImpl;
}

class XmlNode;

/** @brief XML 文档容器(move-only; 节点视图共享其底层数据)。 */
class PICTOR_CORE_API XmlDocument {
public:
    XmlDocument() noexcept = default;
    XmlDocument(XmlDocument const&) = delete;
    XmlDocument& operator=(XmlDocument const&) = delete;
    XmlDocument(XmlDocument&& Other) noexcept;
    XmlDocument& operator=(XmlDocument&& Other) noexcept;
    ~XmlDocument();

    /**
     * @brief 从文件加载 XML 文档。
     * @param Path UTF-8 文件路径;
     * @return 成功返回文档; 失败返回 XmlError(Location 为 Path)。
     */
    [[nodiscard]] static std::expected<XmlDocument, XmlError> loadFromFile(
        std::string_view Path);

    /**
     * @brief 从内存字节解析 XML 文档(数据被拷贝, 调用后即可释放源缓冲)。
     * @param Bytes 原始字节(允许非空终止; 空输入按"无文档元素"失败);
     * @return 成功返回文档; 失败返回 XmlError(Location 为空)。
     * @note 传入字符串字面量时请显式选择重载(std::string_view 或
     *       std::span<char const>), 避免二义性。
     */
    [[nodiscard]] static std::expected<XmlDocument, XmlError> loadFromMemory(
        std::span<char const> Bytes);

    /** @brief loadFromMemory(span) 的 string_view 便捷重载。 */
    [[nodiscard]] static std::expected<XmlDocument, XmlError> loadFromMemory(
        std::string_view Text);

    /**
     * @brief 取文档根元素(首个子元素节点)。
     * @return 根元素节点; 空文档返回空 XmlNode(isNull() == true)。
     * @note 返回的节点与文档共享所有权, 文档析构后仍有效。
     */
    [[nodiscard]] XmlNode root() const;

    /**
     * @brief 将文档序列化写回文件(带缩进, 缺省输出 XML 声明)。
     * @param Path UTF-8 目标路径;
     * @return 成功返回空 expected; 失败返回 XmlError(Location 为 Path)。
     */
    [[nodiscard]] std::expected<void, XmlError> saveToFile(std::string_view Path) const;

    /**
     * @brief 将文档序列化为字符串(带缩进, 缺省输出 XML 声明)。
     * @return 成功返回 XML 文本; 空文档返回 XmlError。
     */
    [[nodiscard]] std::expected<std::string, XmlError> toText() const;

    /** @brief 是否为空文档(默认构造/被移空)。 */
    [[nodiscard]] bool isNull() const noexcept { return Impl == nullptr; }
    /** @brief 是否持有有效文档。 */
    [[nodiscard]] explicit operator bool() const noexcept { return !isNull(); }

private:
    /** @brief 内部构造(仅模块 .cpp 调用; DocumentImpl 在私有头内完整)。 */
    explicit XmlDocument(std::shared_ptr<impl::DocumentImpl> Impl) noexcept;

    std::shared_ptr<impl::DocumentImpl> Impl;
};

} // namespace infra::xml
