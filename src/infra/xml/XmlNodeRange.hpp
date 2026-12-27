#pragma once
// ============================================================================
// XmlNodeRange.hpp — 子节点范围 + 双向迭代器(infra/xml 模块)
// ============================================================================
//
// [语义]
//   XmlNode::children(Name) 返回的轻量范围: 共享底层文档(文档析构后范围
//   仍有效), 迭代时不复制节点数据。支持 range-for / size() / empty() /
//   operator[] 与 std::ranges 算法(如 views::filter)。
//
// [复杂度]
//   迭代器为双向: ++ 与 --(非末端)每一步 O(1)(跳过非匹配兄弟时的整体
//   遍历仍为 O(兄弟总数)); -- 从末端定位最后一个匹配为 O(n)。size() 为
//   O(n); operator[] 为 O(Index)(文档内没有按序号直达的 API), 越界返回
//   空节点。
//
// [迭代器注意事项]
//   * 默认构造的迭代器即"末端"哨兵, 可与任何同类型末端比较;
//   * 相等性按节点身份比较(允许跨范围对象比较);
//   * 解引用末端迭代器为未定义行为(与标准迭代器一致);
//   * 迭代期间修改文档会使迭代器失效(pugi 语义, 不做检查)。

#include <infra/common/Export.hpp>

#include <cstddef>
#include <iterator>
#include <memory>
#include <string>

namespace infra::xml {

namespace impl {
struct NodeImpl;
struct NodeRangeImpl;
}

class XmlNode;

/** @brief 子节点范围(双向迭代; 轻量视图, 共享底层文档)。 */
class PICTOR_CORE_API XmlNodeRange {
public:
    /** @brief 双向迭代器(默认构造 = 末端哨兵)。 */
    class Iterator {
    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept = std::bidirectional_iterator_tag;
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

        /** @brief 当前节点(末端解引用为未定义行为)。 */
        [[nodiscard]] XmlNode operator*() const;

        Iterator& operator++();
        Iterator operator++(int);
        Iterator& operator--();
        Iterator operator--(int);

        /** @brief 相等比较(按节点身份; 允许跨范围对象比较)。 */
        [[nodiscard]] bool operator==(Iterator const& Other) const noexcept;
        [[nodiscard]] bool operator!=(Iterator const& Other) const noexcept
        {
            return !(*this == Other);
        }

    private:
        friend class XmlNodeRange;
        /** @brief 内部构造: Range 为范围上下文, Current 为当前节点(空 = 末端)。 */
        Iterator(std::shared_ptr<impl::NodeRangeImpl> Range,
                 std::shared_ptr<impl::NodeImpl> Current);

        std::shared_ptr<impl::NodeRangeImpl> Range;    // 空 = 默认构造哨兵
        std::shared_ptr<impl::NodeImpl> Current;       // 空 = 末端
    };

    using iterator = Iterator;
    using const_iterator = Iterator;
    using value_type = XmlNode;

    XmlNodeRange() noexcept = default;
    XmlNodeRange(XmlNodeRange const& Other) noexcept = default;
    XmlNodeRange(XmlNodeRange&& Other) noexcept = default;
    XmlNodeRange& operator=(XmlNodeRange const& Other) noexcept;
    XmlNodeRange& operator=(XmlNodeRange&& Other) noexcept;
    ~XmlNodeRange();

    /** @brief 首个匹配子节点的迭代器(无匹配 = 末端)。 */
    [[nodiscard]] Iterator begin() const;
    /** @brief 末端哨兵。 */
    [[nodiscard]] Iterator end() const noexcept;

    /** @brief 匹配子节点数量(O(n))。 */
    [[nodiscard]] size_t size() const;
    /** @brief 是否无匹配子节点。 */
    [[nodiscard]] bool empty() const noexcept;
    /**
     * @brief 按序号取匹配子节点(O(Index))。
     * @param Index 0 起始序号;
     * @return 越界返回空节点。
     */
    [[nodiscard]] XmlNode operator[](size_t Index) const;

    /** @brief 内部构造(仅模块 .cpp 调用; NodeRangeImpl 在私有头内完整, 外部无法构造)。 */
    explicit XmlNodeRange(std::shared_ptr<impl::NodeRangeImpl> Impl) noexcept;

private:
    std::shared_ptr<impl::NodeRangeImpl> Impl;
};

} // namespace infra::xml
