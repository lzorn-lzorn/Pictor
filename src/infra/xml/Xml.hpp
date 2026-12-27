#pragma once
// ============================================================================
// Xml.hpp — infra/xml 模块统一入口
// ============================================================================
//
// pugixml 之上的现代 C++20/23 DOM 封装(pugixml 为 PRIVATE 依赖, 任何
// pugixml 类型不出现在公共头)。错误统一经 std::expected<T, XmlError>
// 报告; 节点/属性/范围为共享所有权的轻量视图。消费方直接链接 InfraXml
// (不进入 Infra 伞形目标)。
//
// 典型用法:
//   auto Result = infra::xml::XmlDocument::loadFromFile("content.xml");
//   if (!Result) return;                      // Result.error().message()
//   infra::xml::XmlNode Root = Result->root();
//   for (infra::xml::XmlNode Item : Root.children("item")) {
//       if (auto Hp = Item.findChild("hp")) {
//           int64_t const Value = Hp->text() ...
//       }
//   }

#include <infra/xml/XmlAttribute.hpp>
#include <infra/xml/XmlAttributeRange.hpp>
#include <infra/xml/XmlDocument.hpp>
#include <infra/xml/XmlError.hpp>
#include <infra/xml/XmlNode.hpp>
#include <infra/xml/XmlNodeRange.hpp>
#include <infra/xml/XmlXPathRange.hpp>
