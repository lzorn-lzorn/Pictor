#pragma once
// ============================================================================
// XmlError.hpp — infra/xml 模块的统一错误值类型
// ============================================================================
//
// [错误模型]
//   模块内所有可恢复失败经 std::expected<T, XmlError> 报告; 异常只留给
//   内存分配失败等不可恢复条件(std::bad_alloc 可穿透)。pugixml 解析错误与
//   XPath 查询异常在模块边界内被捕获并转换为 XmlError, 不向外泄漏。
//
// [字段语义]
//   * Message  — 人类可读诊断, 携带上下文: 属性类型转换失败含宿主节点
//                绝对路径(如 "/root/item[2]/hp"), XPath 失败含查询文本与
//                上下文节点路径, 解析失败含 pugi 描述与字节偏移;
//   * Location — 文件路径(loadFromFile / saveToFile); 内存解析为空串。
//
// [与工程约定的关系]
//   与 infra::asset::ImportError 一致: 错误作为值在通道内传递, 不跨 DLL
//   抛异常; 本类型全部内联, 无需导出符号。

#include <string>
#include <string_view>
#include <utility>

namespace infra::xml {

/** @brief 统一错误值(可默认构造; 空 Message 表示"无错误"的缺省态)。 */
struct XmlError {
    std::string Message;    // 人类可读诊断(含 XPath 式上下文)
    std::string Location;   // 来源文件路径; 内存解析为空

    /** @brief 诊断文本(只读访问)。 */
    [[nodiscard]] std::string_view message() const noexcept { return Message; }
    /** @brief 来源位置(只读访问)。 */
    [[nodiscard]] std::string_view location() const noexcept { return Location; }
};

/** @brief 构造 XmlError(Location 缺省为空, 对应内存来源)。 */
[[nodiscard]] inline XmlError makeXmlError(std::string Message, std::string Location = {})
{
    return XmlError{std::move(Message), std::move(Location)};
}

} // namespace infra::xml
