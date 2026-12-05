//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_CODEPOINTITERATOR_HPP
#define PICTOR_INFRA_CODEPOINTITERATOR_HPP

/**
 * @file CodePointIterator.hpp
 * @brief 码点迭代器与码点范围: 把 code unit 序列解释为码点序列(折叠代理对/变长解码)。
 *
 * 迭代器分类是诚实的代价声明:
 * - char32_t: 码点即单元, 零解码;
 * - char16_t: 双向迭代, 代理对折叠需要前后探测;
 * - char:     UTF-8 变长解码, operator++/-- 均为 O(1) 有界(解码/回退 ≤ 4 单元)。
 * 迭代器假设输入合法(库内部不变量), 不承担校验职责。
 * C++20 起满足 std::ranges::bidirectional_range, 可直接喂标准 ranges 算法。
 */

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <ranges>

#include <infra/string/detail/Unicode.hpp>

namespace pictor::infra{
/**
 * @brief 码点迭代器: 解码 code unit 序列为 char32_t 码点
 * @tparam CharType 底层字符类型 char / char16_t / char32_t
 * @note 解引用按值返回 char32_t(码点是值语义, 无代理引用)
 */
template<typename CharType>
class CodePointIterator {
public:
    using value_type        = char32_t;
    using difference_type   = std::ptrdiff_t;
    using pointer           = void;
    using reference         = char32_t;
    using iterator_category = std::bidirectional_iterator_tag;

    CodePointIterator() noexcept : Begin(nullptr),
                                   Current(nullptr),
                                   End(nullptr) {
    }

    /**
     * @param Begin 序列起始单元
     * @param Current 当前码点起始单元
     * @param End 序列末尾单元
     */
    CodePointIterator(const CharType *Begin, const CharType *Current, const CharType *End) noexcept
        : Begin(Begin),
          Current(Current),
          End(End) {
    }

    /** @return 当前码点值 */
    char32_t operator*() const noexcept {
        return unicode::Decoder<CharType>::decode(Current, nullptr);
    }

    CodePointIterator &operator++() noexcept {
        Current = unicode::Advance<CharType>::next(Current, End);
        return *this;
    }

    CodePointIterator operator++(int) noexcept {
        CodePointIterator Copy(*this);
        ++(*this);
        return Copy;
    }

    CodePointIterator &operator--() noexcept {
        Current = unicode::Advance<CharType>::prev(Begin, Current);
        return *this;
    }

    CodePointIterator operator--(int) noexcept {
        CodePointIterator Copy(*this);
        --(*this);
        return Copy;
    }

    friend bool operator==(CodePointIterator L, CodePointIterator R) noexcept {
        return L.Current == R.Current;
    }

    friend bool operator!=(CodePointIterator L, CodePointIterator R) noexcept {
        return L.Current != R.Current;
    }

    /** @return 当前码点在序列中的单元偏移(报错定位字节偏移用) */
    [[nodiscard]] std::size_t codeUnitIndex() const noexcept {
        return static_cast<std::size_t>(Current - Begin);
    }

private:
    const CharType *Begin;
    const CharType *Current;
    const CharType *End;
};

/**
 * @brief 码点范围: 轻量视图, 不拥有数据
 * @tparam CharType 底层字符类型 char / char16_t / char32_t
 */
template<typename CharType>
class CodePointRange {
public:
    using iterator = CodePointIterator<CharType>;

    CodePointRange() noexcept : Begin(nullptr),
                                End(nullptr) {
    }

    /**
     * @param Begin 序列起始单元
     * @param End 序列末尾单元
     */
    CodePointRange(const CharType *Begin, const CharType *End) noexcept : Begin(Begin),
                                                                          End(End) {
    }

    iterator begin() const noexcept {
        return iterator(Begin, Begin, End);
    }

    iterator end() const noexcept {
        return iterator(Begin, End, End);
    }

    [[nodiscard]] bool isEmpty() const noexcept {
        return Begin == End;
    }

    [[nodiscard]] const CharType *data() const noexcept {
        return Begin;
    }

    [[nodiscard]] std::size_t unitCount() const noexcept {
        return static_cast<std::size_t>(End - Begin);
    }

    /**
     * @brief 码点个数
     * @note O(n): 变长编码必须逐码点扫描; 频繁需要长度时缓存结果
     */
    [[nodiscard]] std::size_t count() const noexcept {
        std::size_t N = 0;
        for (const CharType *P = Begin; P != End; P = unicode::Advance<CharType>::next(P, End)) {
            ++N;
        }
        return N;
    }

private:
    const CharType *Begin;
    const CharType *End;
};
} // namespace pictor::infra

#endif //PICTOR_INFRA_CODEPOINTITERATOR_HPP
