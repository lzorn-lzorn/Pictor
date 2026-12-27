#pragma once
// ============================================================================
// XmlAttributeRange.hpp — 属性范围 + 双向迭代器(infra/xml 模块)
// ============================================================================
//
// [语义]
//   XmlNode::attributes() 返回的轻量范围: 共享底层文档, 迭代时不复制属性
//   数据。支持 range-for / size() / empty() / operator[] 与 std::ranges
//   算法(如 views::filter)。
//
// [复杂度与注意事项]
//   同 XmlNodeRange: 迭代器双向, -- 从末端定位最后一个属性为 O(1),
//   size() O(n), operator[] O(Index) 且越界返回空属性; 默认构造迭代器
//   为末端哨兵; 迭代期间修改文档使迭代器失效。

#include <infra/common/Export.hpp>

#include <cstddef>
#include <iterator>
#include <memory>

namespace infra::xml {

namespace impl {
struct AttributeImpl;
struct AttributeRangeImpl;
}

class XmlAttribute;

/** @brief 属性范围(双向迭代; 轻量视图, 共享底层文档)。 */
class PICTOR_CORE_API XmlAttributeRange {
public:
    /** @brief 双向迭代器(默认构造 = 末端哨兵)。 */
    class Iterator {
    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept = std::bidirectional_iterator_tag;
        using value_type = XmlAttribute;
        using difference_type = ptrdiff_t;
        using reference = XmlAttribute;
        using pointer = void;

        Iterator() noexcept = default;
        Iterator(Iterator const& Other) noexcept = default;
        Iterator(Iterator&& Other) noexcept = default;
        Iterator& operator=(Iterator const& Other) noexcept;
        Iterator& operator=(Iterator&& Other) noexcept;
        ~Iterator();

        /** @brief 当前属性(末端解引用为未定义行为)。 */
        [[nodiscard]] XmlAttribute operator*() const;

        Iterator& operator++();
        Iterator operator++(int);
        Iterator& operator--();
        Iterator operator--(int);

        /** @brief 相等比较(按属性身份; 允许跨范围对象比较)。 */
        [[nodiscard]] bool operator==(Iterator const& Other) const noexcept;
        [[nodiscard]] bool operator!=(Iterator const& Other) const noexcept
        {
            return !(*this == Other);
        }

    private:
        friend class XmlAttributeRange;
        /** @brief 内部构造: Range 为范围上下文, Current 为当前属性(空 = 末端)。 */
        Iterator(std::shared_ptr<impl::AttributeRangeImpl> Range,
                 std::shared_ptr<impl::AttributeImpl> Current);

        std::shared_ptr<impl::AttributeRangeImpl> Range;   // 空 = 默认构造哨兵
        std::shared_ptr<impl::AttributeImpl> Current;      // 空 = 末端
    };

    using iterator = Iterator;
    using const_iterator = Iterator;
    using value_type = XmlAttribute;

    XmlAttributeRange() noexcept = default;
    XmlAttributeRange(XmlAttributeRange const& Other) noexcept = default;
    XmlAttributeRange(XmlAttributeRange&& Other) noexcept = default;
    XmlAttributeRange& operator=(XmlAttributeRange const& Other) noexcept;
    XmlAttributeRange& operator=(XmlAttributeRange&& Other) noexcept;
    ~XmlAttributeRange();

    /** @brief 首个属性的迭代器(无属性 = 末端)。 */
    [[nodiscard]] Iterator begin() const;
    /** @brief 末端哨兵。 */
    [[nodiscard]] Iterator end() const noexcept;

    /** @brief 属性数量(O(n))。 */
    [[nodiscard]] size_t size() const;
    /** @brief 是否无属性。 */
    [[nodiscard]] bool empty() const noexcept;
    /**
     * @brief 按序号取属性(O(Index))。
     * @param Index 0 起始序号;
     * @return 越界返回空属性。
     */
    [[nodiscard]] XmlAttribute operator[](size_t Index) const;

    /** @brief 内部构造(仅模块 .cpp 调用; AttributeRangeImpl 在私有头内完整, 外部无法构造)。 */
    explicit XmlAttributeRange(std::shared_ptr<impl::AttributeRangeImpl> Impl) noexcept;

private:
    std::shared_ptr<impl::AttributeRangeImpl> Impl;
};

} // namespace infra::xml
