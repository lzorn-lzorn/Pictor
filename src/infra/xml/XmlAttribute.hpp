#pragma once
// ============================================================================
// XmlAttribute.hpp — 属性轻量视图 + 严格类型转换(infra/xml 模块)
// ============================================================================
//
// [语义]
//   XmlAttribute 与 XmlNode 同为共享所有权的轻量视图: 拷贝共享底层
//   AttributeImpl(文档共享指针 + pugi 属性句柄 + 宿主节点路径), 文档析构
//   后视图依然有效。
//
// [转换语义(as*)]
//   与 pugi 的"失败回退默认值"不同, asInt64/asDouble/asBool 为严格转换:
//   值必须完整符合目标格式, 否则返回 XmlError(Message 含属性名、宿主
//   节点路径(如 /root/item[2]/hp)与原始值, 便于定位数据问题)。
//     * asInt64: 可选前导 +/- 的十进制整数(std::from_chars 语法, 溢出报错);
//     * asDouble: 十进制浮点(std::from_chars general 语法, 接受 inf/nan);
//     * asBool:   "true"/"false"/"1"/"0"/"yes"/"no"(大小写不敏感);
//     * asString: 永不失败, 返回独立持有的 std::string。

#include <infra/common/Export.hpp>

#include <infra/xml/XmlError.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

namespace infra::xml {

namespace impl {
struct AttributeImpl;
}

/** @brief 属性轻量视图(默认构造为空属性; 可拷贝/移动)。 */
class PICTOR_CORE_API XmlAttribute {
public:
    XmlAttribute() noexcept = default;
    XmlAttribute(XmlAttribute const& Other) noexcept = default;
    XmlAttribute(XmlAttribute&& Other) noexcept = default;
    XmlAttribute& operator=(XmlAttribute const& Other) noexcept;
    XmlAttribute& operator=(XmlAttribute&& Other) noexcept;
    ~XmlAttribute();

    /** @brief 属性名; 空属性返回空串(视图与文档同生命周期)。 */
    [[nodiscard]] std::string_view name() const noexcept;

    /** @brief 属性原始值; 空属性返回空串(视图与文档同生命周期)。 */
    [[nodiscard]] std::string_view value() const noexcept;

    /** @brief 是否为空属性(默认构造/未找到)。 */
    [[nodiscard]] bool isNull() const noexcept;
    /** @brief 是否为有效属性。 */
    [[nodiscard]] explicit operator bool() const noexcept { return !isNull(); }

    /**
     * @brief 设置属性值(空属性为无操作)。
     * @param Value 新值;
     * @note 内存分配失败抛 std::bad_alloc。
     */
    void setValue(std::string_view Value);

    /** @brief 属性值的独立拷贝(永不失败; 空属性返回空串)。 */
    [[nodiscard]] std::string asString() const;

    /**
     * @brief 严格解析为 int64_t。
     * @return 成功返回数值; 格式非法/溢出/空属性返回 XmlError。
     */
    [[nodiscard]] std::expected<int64_t, XmlError> asInt64() const;

    /**
     * @brief 严格解析为 double。
     * @return 成功返回数值; 格式非法/空属性返回 XmlError。
     */
    [[nodiscard]] std::expected<double, XmlError> asDouble() const;

    /**
     * @brief 严格解析为 bool(true/false/1/0/yes/no, 大小写不敏感)。
     * @return 成功返回布尔; 格式非法/空属性返回 XmlError。
     */
    [[nodiscard]] std::expected<bool, XmlError> asBool() const;

    /** @brief 内部构造(仅模块 .cpp 调用; AttributeImpl 在私有头内完整, 外部无法构造)。 */
    explicit XmlAttribute(std::shared_ptr<impl::AttributeImpl> Impl) noexcept;

private:
    std::shared_ptr<impl::AttributeImpl> Impl;
};

} // namespace infra::xml
