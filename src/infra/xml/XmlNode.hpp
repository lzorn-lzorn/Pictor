#pragma once
// ============================================================================
// XmlNode.hpp — 节点轻量视图(infra/xml 模块)
// ============================================================================
//
// [语义]
//   XmlNode 是 DOM 节点的轻量句柄: 拷贝只复制 shared_ptr(共享底层
//   NodeImpl = 文档共享指针 + pugi 节点句柄), 不复制节点数据。所有节点
//   视图与 XmlDocument 共享底层文档 —— 文档对象析构后视图依然有效。
//
// [命名约定]
//   name()/text() 为 O(1) 只读; find* 查找子节点/属性/兄弟(至少 O(n));
//   append*/set* 修改文档(修改是单线程契约, 见 impl/XmlImpl.hpp)。
//
// [返回的视图有效期]
//   name()/text()/attribute::value() 返回的 string_view 与底层文档同生命
//   周期; 若需要独立持有请用 XmlAttribute::asString()(返回 std::string)。

#include <infra/common/Export.hpp>

#include <infra/xml/XmlError.hpp>

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace infra::xml {

namespace impl {
struct NodeImpl;
}

class XmlAttribute;
class XmlAttributeRange;
class XmlDocument;
class XmlNodeRange;
class XmlXPathRange;

/** @brief 节点轻量视图(默认构造为空节点; 可拷贝/移动)。 */
class PICTOR_CORE_API XmlNode {
public:
    XmlNode() noexcept = default;
    XmlNode(XmlNode const& Other) noexcept = default;
    XmlNode(XmlNode&& Other) noexcept = default;
    XmlNode& operator=(XmlNode const& Other) noexcept;
    XmlNode& operator=(XmlNode&& Other) noexcept;
    ~XmlNode();

    /**
     * @brief 节点名(元素标签名); 空节点返回空串。
     * @note 返回视图与底层文档同生命周期。
     */
    [[nodiscard]] std::string_view name() const noexcept;

    /**
     * @brief 节点的直接文本内容(PCDATA/CDATA 子节点拼接)。
     * @note 与 pugi 语义一致: 仅本节点的文本子节点, 不含更深层文本。
     */
    [[nodiscard]] std::string_view text() const noexcept;

    /** @brief 是否为空节点(默认构造/未找到)。 */
    [[nodiscard]] bool isNull() const noexcept;
    /** @brief 是否为有效节点。 */
    [[nodiscard]] explicit operator bool() const noexcept { return !isNull(); }

    /**
     * @brief 节点的 XPath 式绝对路径(如 "/root/item[2]/hp"), 诊断与日志用。
     * @return 空节点返回空串; 序号为同名兄弟中的位置(仅 >1 时写出)。
     */
    [[nodiscard]] std::string path() const;

    /**
     * @brief 查找第一个名为 Name 的子元素。
     * @param Name 子元素名;
     * @return 找到返回节点; 不存在返回 nullopt。
     */
    [[nodiscard]] std::optional<XmlNode> findChild(std::string_view Name) const noexcept;

    /** @brief 第一个子节点(任意类型); 无子节点返回 nullopt。 */
    [[nodiscard]] std::optional<XmlNode> findFirstChild() const noexcept;

    /**
     * @brief 下一个兄弟节点; Name 非空时只匹配同名兄弟。
     * @param Name 兄弟节点名(空 = 任意名);
     * @return 不存在返回 nullopt。
     */
    [[nodiscard]] std::optional<XmlNode> findNextSibling(
        std::string_view Name = {}) const noexcept;

    /**
     * @brief 父节点; 根元素返回文档节点(名为空); 无父节点返回 nullopt。
     */
    [[nodiscard]] std::optional<XmlNode> findParent() const noexcept;

    /**
     * @brief 查找名为 Name 的属性。
     * @return 找到返回属性; 不存在返回 nullopt。
     */
    [[nodiscard]] std::optional<XmlAttribute> findAttribute(
        std::string_view Name) const noexcept;

    /**
     * @brief 子节点范围(Name 非空时只含同名子节点; 空 = 全部)。
     * @return 双向可迭代范围(支持 range-for / size / operator[])。
     */
    [[nodiscard]] XmlNodeRange children(std::string_view Name = {}) const;

    /** @brief 属性范围(双向可迭代)。 */
    [[nodiscard]] XmlAttributeRange attributes() const;

    /**
     * @brief 以本节点为上下文求值 XPath 查询。
     * @param Query XPath 1.0 查询文本;
     * @return 结果节点范围(无匹配 = 空范围); 查询语法非法返回 XmlError
     *         (Message 含查询文本与上下文节点路径)。
     */
    [[nodiscard]] std::expected<XmlXPathRange, XmlError> xpath(
        std::string_view Query) const;

    /**
     * @brief 追加名为 Name 的子元素。
     * @return 新节点; 空宿主或分配失败返回空节点。
     */
    XmlNode appendChild(std::string_view Name);

    /**
     * @brief 追加名为 Name 的属性(不设值)。
     * @return 新属性; 空宿主或分配失败返回空属性。
     */
    XmlAttribute appendAttribute(std::string_view Name);

    /**
     * @brief 设置本节点的直接文本内容(替换既有文本子节点)。
     * @param Text 新文本;
     * @note 空宿主为无操作; 内存分配失败抛 std::bad_alloc。
     */
    void setText(std::string_view Text);

    /**
     * @brief 设置属性值: 已有同名属性则更新, 否则追加新属性。
     * @param Name  属性名;
     * @param Value 属性值;
     * @return 目标属性; 空宿主或分配失败返回空属性。
     */
    XmlAttribute setAttribute(std::string_view Name, std::string_view Value);

    /** @brief 内部构造(仅模块 .cpp 调用; NodeImpl 在私有头内完整, 外部无法构造)。 */
    explicit XmlNode(std::shared_ptr<impl::NodeImpl> Impl) noexcept;

private:
    std::shared_ptr<impl::NodeImpl> Impl;
};

} // namespace infra::xml
