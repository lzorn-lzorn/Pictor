#pragma once
// ============================================================================
// XmlImpl.hpp — infra/xml 模块内部实现头(私有依赖边界)
// ============================================================================
//
// [为什么存在]
//   pugixml 是 infra/xml 的 PRIVATE 依赖: 任何 pugixml 类型不得出现在公共
//   头(src/infra/xml/*.hpp)中。本头集中声明所有持有 pugi::xml_* 句柄的
//   内部结构, 仅允许模块自身的 .cpp 包含(公共头只前向声明这些结构,
//   以 std::shared_ptr<不完整类型> 方式持有, 所有特殊成员在 .cpp 内定义)。
//
// [所有权模型]
//   DocumentImpl 由 XmlDocument / XmlNode / XmlAttribute / 各 Range 共享
//   持有 —— 节点与属性是"共享所有权的轻量视图": 即使 XmlDocument 对象先
//   析构, 只要视图仍存活, 底层 pugi::xml_document 与其中的数据就保持有效。
//
// [线程契约]
//   文档数据本身是单线程的: 同一文档的并发修改不被支持; 多线程只读共享
//   允许(shared_ptr 引用计数与 pugi 只读访问均安全)。

#include <pugixml.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace infra::xml::impl {

/** @brief 文档内部状态: pugi 文档本体 + 来源标签(错误诊断用)。 */
struct DocumentImpl {
    pugi::xml_document Doc;   // pugi 文档本体(唯一持有者)
    std::string SourceName;   // 来源标签: 文件路径(loadFromFile)或 "<memory>"
};

/** @brief 节点视图内部状态: 共享的文档 + pugi 节点句柄。 */
struct NodeImpl {
    std::shared_ptr<DocumentImpl> Owner;   // 文档共享所有权(防悬垂)
    pugi::xml_node Node;                   // pugi 节点句柄(轻量视图)
};

/** @brief 属性视图内部状态: 共享的文档 + pugi 属性句柄 + 宿主节点路径。 */
struct AttributeImpl {
    std::shared_ptr<DocumentImpl> Owner;   // 文档共享所有权(防悬垂)
    pugi::xml_attribute Attr;              // pugi 属性句柄(轻量视图)
    std::string NodePath;                  // 创建时宿主节点的绝对路径(错误上下文)
};

/** @brief children() 范围内部状态: 根节点 + 名称过滤(空 = 不过滤)。 */
struct NodeRangeImpl {
    std::shared_ptr<DocumentImpl> Owner;
    pugi::xml_node Root;       // 遍历的父节点
    std::string NameFilter;    // 子节点名过滤; 空串 = 全部子节点
};

/** @brief attributes() 范围内部状态。 */
struct AttributeRangeImpl {
    std::shared_ptr<DocumentImpl> Owner;
    pugi::xml_node Root;       // 遍历的宿主节点
};

/** @brief xpath() 范围内部状态: pugi XPath 结果集(向量语义, 随机访问)。 */
struct XPathRangeImpl {
    std::shared_ptr<DocumentImpl> Owner;
    pugi::xpath_node_set Nodes;
};

/**
 * @brief 构建 XPath 式绝对路径(如 "/root/item[2]/hp")。
 * @param Node 目标节点; 空节点返回空串;
 * @return 各段的序号为"同名前面兄弟数 + 1", 仅 >1 时写出(与 XPath
 *         缩写语法一致); 文档节点(无名)终止路径。
 */
[[nodiscard]] inline std::string buildNodePath(pugi::xml_node Node)
{
    if (!Node) {
        return {};
    }
    std::vector<std::string> Segments;
    for (pugi::xml_node Current = Node; Current; Current = Current.parent()) {
        std::string_view const Name = Current.name();
        if (Name.empty()) {
            break;   // 文档节点或无名节点: 路径到此为止
        }
        size_t Position = 1;
        for (pugi::xml_node Sibling = Current.previous_sibling(); Sibling;
             Sibling = Sibling.previous_sibling()) {
            if (Sibling.name() == Name) {
                ++Position;
            }
        }
        std::string Segment(Name);
        if (Position > 1) {
            Segment += '[' + std::to_string(Position) + ']';
        }
        Segments.push_back(std::move(Segment));
    }
    std::string Result;
    for (auto It = Segments.rbegin(); It != Segments.rend(); ++It) {
        Result += '/';
        Result += *It;
    }
    return Result;
}

} // namespace infra::xml::impl
