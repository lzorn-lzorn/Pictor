#pragma once
// ============================================================================
// XmlXPathRange.hpp — XPath 结果范围 + 随机访问迭代器(infra/xml 模块)
// ============================================================================
//
// [语义]
//   XmlNode::xpath(Query) 的结果: pugi xpath_node_set 的轻量封装(向量
//   语义, 随机访问)。范围共享底层文档 —— 文档析构后结果仍有效。支持
//   range-for / size() / empty() / operator[] 与 std::ranges 算法。
//
// [值类型]
//   value_type 为 XmlNode: 查询命中节点时返回该节点; 查询命中属性时
//   返回空节点(XmlNode::isNull() == true, 本封装聚焦节点查询, 属性结果
//   丢弃)。典型用法: xpath("/root/item[@id='2']/hp")。
//
// [复杂度]
//   迭代器为随机访问(O(1) 步进); 解引用 O(1)(含一次内部句柄分配)。
//
// [迭代器注意事项]
//   * begin()/end() 必须取自同一范围对象(相等性按范围身份 + 序号比较);
//   * 越界解引用返回空节点(不做未定义行为检查之外的强约束);
//   * 结果集为查询时刻的快照, 之后修改文档不影响本范围内容。

#include <infra/common/Export.hpp>

#include <compare>
#include <cstddef>
#include <iterator>
#include <memory>
#include <utility>

namespace infra::xml {

namespace impl {
struct NodeImpl;
struct XPathRangeImpl;
}

class XmlNode;

/** @brief XPath 结果范围(随机访问迭代; 轻量视图, 共享底层文档)。 */
class PICTOR_CORE_API XmlXPathRange {
public:
    /** @brief 随机访问迭代器(基于结果集序号)。 */
    class Iterator {
    public:
        using iterator_category = std::random_access_iterator_tag;
        using iterator_concept = std::random_access_iterator_tag;
        using value_type = XmlNode;
        using difference_type = ptrdiff_t;
        using reference = XmlNode;
        using pointer = void;

        Iterator() noexcept = default;
        Iterator(Iterator const& Other) noexcept = default;
        Iterator(Iterator&& Other) noexcept = default;
        Iterator& operator=(Iterator const& Other) noexcept;
        Iterator& operator=(Iterator&& Other) noexcept;
        ~Iterator();

        /** @brief 当前节点(越界返回空节点)。 */
        [[nodiscard]] XmlNode operator*() const;
        /** @brief 偏移 N 后的节点(越界返回空节点)。 */
        [[nodiscard]] XmlNode operator[](difference_type N) const;

        Iterator& operator++() noexcept;
        Iterator operator++(int) noexcept;
        Iterator& operator--() noexcept;
        Iterator operator--(int) noexcept;
        Iterator& operator+=(difference_type N) noexcept;
        Iterator& operator-=(difference_type N) noexcept;

        friend Iterator operator+(Iterator It, difference_type N) noexcept
        {
            It += N;
            return It;
        }
        friend Iterator operator-(Iterator It, difference_type N) noexcept
        {
            It -= N;
            return It;
        }
        /** @brief 序号差(两迭代器须取自同一范围)。 */
        friend difference_type operator-(Iterator const& Left, Iterator const& Right) noexcept
        {
            return static_cast<difference_type>(Left.Index)
                - static_cast<difference_type>(Right.Index);
        }

        /** @brief 相等比较(按范围身份 + 序号)。 */
        [[nodiscard]] bool operator==(Iterator const& Other) const noexcept
        {
            return Range == Other.Range && Index == Other.Index;
        }
        /** @brief 三路比较(按范围身份 + 序号; 派生 < <= > >= !=)。 */
        [[nodiscard]] std::strong_ordering operator<=>(Iterator const& Other) const noexcept
        {
            return std::make_pair(Range.get(), Index)
                <=> std::make_pair(Other.Range.get(), Other.Index);
        }

    private:
        friend class XmlXPathRange;
        /** @brief 内部构造(仅模块 .cpp 调用)。 */
        Iterator(std::shared_ptr<impl::XPathRangeImpl> Range, size_t Index) noexcept;

        std::shared_ptr<impl::XPathRangeImpl> Range;
        size_t Index{0};
    };

    using iterator = Iterator;
    using const_iterator = Iterator;
    using value_type = XmlNode;

    XmlXPathRange() noexcept = default;
    XmlXPathRange(XmlXPathRange const& Other) noexcept = default;
    XmlXPathRange(XmlXPathRange&& Other) noexcept = default;
    XmlXPathRange& operator=(XmlXPathRange const& Other) noexcept;
    XmlXPathRange& operator=(XmlXPathRange&& Other) noexcept;
    ~XmlXPathRange();

    /** @brief 首元素迭代器(空集 = 末端)。 */
    [[nodiscard]] Iterator begin() const noexcept;
    /** @brief 末端哨兵(与 begin 同范围)。 */
    [[nodiscard]] Iterator end() const noexcept;

    /** @brief 结果数量(O(1))。 */
    [[nodiscard]] size_t size() const noexcept;
    /** @brief 是否为空结果集。 */
    [[nodiscard]] bool empty() const noexcept;
    /**
     * @brief 按序号取结果节点(O(1))。
     * @param Index 0 起始序号;
     * @return 越界返回空节点。
     */
    [[nodiscard]] XmlNode operator[](size_t Index) const;

    /** @brief 内部构造(仅模块 .cpp 调用; XPathRangeImpl 在私有头内完整, 外部无法构造)。 */
    explicit XmlXPathRange(std::shared_ptr<impl::XPathRangeImpl> Impl) noexcept;

private:
    std::shared_ptr<impl::XPathRangeImpl> Impl;
};

} // namespace infra::xml
