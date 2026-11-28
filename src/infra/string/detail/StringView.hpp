//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_STRINGVIEW_HPP
#define PICTOR_INFRA_STRINGVIEW_HPP

/**
 * @file StringView.hpp
 * @brief 非拥有字符串视图: 16 字节(指针 + 长度), 字符串库的公共比较/参数类型。
 *
 * - 一切操作以 size 为准, 内容可含 '\0';
 * - 比较矩阵的统一机制: 所有字符串类型可隐式退化为 StringView,
 *   比较函数只实现 view × view 一次, 其余组合由隐式转换覆盖;
 * - 查找族成员(find/rfind/count/startsWith/endsWith)提供 ASCII 快路径
 *   (char 特化经 char_traits 底层 memchr 实现);
 * - 码点访问走 chars()(CodePointRange), 解码代价显式化。
 * - 类模板命名 BasicStringView(与 BasicString 对称); StringView/StringView16/
 *   StringView32 为常用别名。裸名别名同时规避某 MSVC 版本在 C++14 模式下
 *   "全默认模板实参的类模板不能裸用" 的回归缺陷。
 */

#include <cstddef>
#include <string>

#include <infra/common/VersionCompatibility.hpp>
#include <infra/string/detail/CodePointIterator.hpp>

namespace infra{
/**
 * @brief 非拥有字符串视图
 * @tparam CharType 底层字符类型 char / char16_t / char32_t
 */
template<typename CharType>
class BasicStringView {
public:
    using value_type       = CharType;
    using size_type        = std::size_t;
    using difference_type  = std::ptrdiff_t;
    using const_iterator   = const CharType *;
    using const_pointer    = const CharType *;
    using const_reference  = const CharType &;
    using code_point_range = CodePointRange<CharType>;

    /** @brief 未找到哨兵值 */
    static constexpr size_type NPos = static_cast<size_type>(-1);

    constexpr BasicStringView() noexcept : Data(nullptr),
                                           Size(0) {
    }

    /**
     * @param Str NUL 结尾字符串; nullptr 视为空
     * @note constexpr 长度计算为递归实现, C++11 限制深度约 512
     */
    constexpr BasicStringView(const CharType *Str) noexcept
        : Data(Str),
          Size(Str ? constLength(Str) : 0) {
    }

    /**
     * @param Data 序列起始
     * @param Size 单元数(内容可含 '\0')
     */
    constexpr BasicStringView(const CharType *Data, size_type Size) noexcept : Data(Data),
                                                                               Size(Size) {
    }

#if PICTOR_HAS_CPP17
    /** @brief 从标准库 string_view 构造(C++17+ 互操作) */
    BasicStringView(std::basic_string_view<CharType> View) noexcept
        : Data(View.data()),
          Size(View.size()) {
    }

    /** @brief 隐式退化为标准库 string_view(char→std::string_view, char16_t→u16string_view 等) */
    constexpr operator std::basic_string_view<CharType>() const noexcept {
        return std::basic_string_view<CharType>(Data, Size);
    }
#endif

    NODISCARD constexpr const CharType *data() const noexcept {
        return Data;
    }

    NODISCARD constexpr size_type size() const noexcept {
        return Size;
    }

    NODISCARD constexpr bool isEmpty() const noexcept {
        return Size == 0;
    }

    constexpr const CharType *begin() const noexcept {
        return Data;
    }

    constexpr const CharType *end() const noexcept {
        return Data + Size;
    }

    constexpr const CharType &operator[](size_type Index) const noexcept {
        return Data[Index];
    }

    constexpr const CharType &front() const noexcept {
        return Data[0];
    }

    constexpr const CharType &back() const noexcept {
        return Data[Size - 1];
    }

    /**
     * @brief 内容是否纯 ASCII
     * @return 所有单元 < 0x80(合法 UTF-8/16/32 下等价于内容全为 ASCII 码点)
     * @note 重表路径(规范化/大小写/分类)的通用快路径开关
     */
    NODISCARD bool isAscii() const noexcept {
        for (size_type I = 0; I < Size; ++I) {
            if (static_cast<char32_t>(
                    static_cast<typename std::make_unsigned<CharType>::type>(Data[I])) >= 0x80u) {
                return false;
            }
        }
        return true;
    }

    /** @return 码点范围视图(chars() 迭代器分类见 CodePointIterator.hpp) */
    NODISCARD code_point_range chars() const noexcept {
        return code_point_range(Data, Data + Size);
    }

    /**
     * @brief 子视图(非拥有)
     * @param Pos 起始单元偏移; 越界抛 std::out_of_range
     * @param Count 单元数; NPos 表示到末尾
     */
    BasicStringView subview(size_type Pos, size_type Count = NPos) const {
        if (Pos > Size) {
            throw std::out_of_range("BasicStringView::subview: 起始位置越界");
        }
        return BasicStringView(Data + Pos, Count < Size - Pos ? Count : Size - Pos);
    }

    /** @return 去除前 Count 单元后的视图; Count 超过大小时返回空 */
    BasicStringView removePrefix(size_type Count) const noexcept {
        return Count >= Size
                   ? BasicStringView(Data + Size, 0)
                   : BasicStringView(Data + Count, Size - Count);
    }

    /** @return 去除末尾 Count 单元后的视图; Count 超过大小时返回空 */
    BasicStringView removeSuffix(size_type Count) const noexcept {
        return Count >= Size
                   ? BasicStringView(Data, 0)
                   : BasicStringView(Data, Size - Count);
    }

    // ------------------------------------------------------------------
    // 查找(单字符走 char_traits 快路径; 子串为"首字符定位 + 整段比较")
    // ------------------------------------------------------------------

    /**
     * @brief 查找单个字符
     * @param C 目标字符
     * @param Pos 起始单元偏移
     * @return 单元偏移; 未找到返回 NPos
     */
    size_type find(CharType C, size_type Pos = 0) const noexcept {
        if (Pos >= Size) {
            return NPos;
        }
        const CharType *P = std::char_traits<CharType>::find(Data + Pos, Size - Pos, C);
        return P ? static_cast<size_type>(P - Data) : NPos;
    }

    /**
     * @brief 查找子串
     * @param Needle 目标子串; 空串在 Pos 处命中
     * @param Pos 起始单元偏移
     * @return 单元偏移; 未找到返回 NPos
     */
    size_type find(BasicStringView Needle, size_type Pos = 0) const noexcept {
        if (Needle.Size == 0) {
            return Pos <= Size ? Pos : NPos;
        }
        if (Needle.Size > Size || Pos > Size - Needle.Size) {
            return NPos;
        }
        const CharType *First =
            std::char_traits<CharType>::find(Data + Pos, Size - Pos - Needle.Size + 1, Needle.Data[0]);
        while (First) {
            if (std::char_traits<CharType>::compare(First, Needle.Data, Needle.Size) == 0) {
                return static_cast<size_type>(First - Data);
            }
            const size_type Next = static_cast<size_type>(First - Data) + 1;
            First                = std::char_traits<CharType>::find(First + 1,
                                                                    Size - Next - Needle.Size + 1,
                                                                    Needle.Data[0]);
        }
        return NPos;
    }

    /**
     * @brief 反向查找单个字符
     * @param C 目标字符
     * @param Pos 查找终点(不含); NPos 表示到末尾
     * @return 单元偏移; 未找到返回 NPos
     */
    size_type rfind(CharType C, size_type Pos = NPos) const noexcept {
        if (Size == 0) {
            return NPos;
        }
        const size_type Start = Pos < Size ? Pos + 1 : Size;
        const CharType *P     = Data + Start;
        while (P != Data) {
            if (*--P == C) {
                return static_cast<size_type>(P - Data);
            }
        }
        return NPos;
    }

    /**
     * @brief 反向查找子串
     * @param Needle 目标子串; 空串返回 min(Pos, size)
     * @param Pos 查找终点(不含); NPos 表示到末尾
     * @return 单元偏移; 未找到返回 NPos
     */
    size_type rfind(BasicStringView Needle, size_type Pos = NPos) const noexcept {
        if (Needle.Size == 0) {
            return Pos < Size ? Pos : Size;
        }
        if (Needle.Size > Size) {
            return NPos;
        }
        size_type I = Pos < Size - Needle.Size ? Pos : Size - Needle.Size;
        while (true) {
            if (std::char_traits<CharType>::compare(Data + I, Needle.Data, Needle.Size) == 0) {
                return I;
            }
            if (I == 0) {
                break;
            }
            --I;
        }
        return NPos;
    }

    /** @return 第一个命中 Chars 中任一字符的单元偏移; 未找到返回 NPos */
    size_type findFirstOf(BasicStringView Chars) const noexcept {
        for (size_type I = 0; I < Size; ++I) {
            if (Chars.find(Data[I]) != NPos) {
                return I;
            }
        }
        return NPos;
    }

    /** @return 最后一个命中 Chars 中任一字符的单元偏移; 未找到返回 NPos */
    size_type findLastOf(BasicStringView Chars) const noexcept {
        for (size_type I = Size; I > 0; --I) {
            if (Chars.find(Data[I - 1]) != NPos) {
                return I - 1;
            }
        }
        return NPos;
    }

    /** @return 字符 C 的出现次数 */
    size_type count(CharType C) const noexcept {
        size_type N = 0;
        for (size_type I = 0; I < Size; ++I) {
            if (Data[I] == C) {
                ++N;
            }
        }
        return N;
    }

    bool startsWith(BasicStringView Prefix) const noexcept {
        return Size >= Prefix.Size &&
               std::char_traits<CharType>::compare(Data, Prefix.Data, Prefix.Size) == 0;
    }

    bool endsWith(BasicStringView Suffix) const noexcept {
        return Size >= Suffix.Size &&
               std::char_traits<CharType>::compare(Data + Size - Suffix.Size,
                                                   Suffix.Data,
                                                   Suffix.Size) == 0;
    }

    bool contains(BasicStringView Needle) const noexcept {
        return find(Needle) != NPos;
    }

    bool contains(CharType C) const noexcept {
        return find(C) != NPos;
    }

    /**
     * @brief 物化为标准库字符串(显式, 交互逃生口)
     */
    std::basic_string<CharType> toStdBasicString() const {
        return std::basic_string<CharType>(Data, Size);
    }

    // ------------------------------------------------------------------
    // 比较: 同编码逐单元比较(UTF-8 字节序 == 码点序, 无需解码);
    // 跨编码比较用 unicode::codepointsEqual / codepointsCompare。
    // ------------------------------------------------------------------

    friend bool operator==(BasicStringView L, BasicStringView R) noexcept {
        return L.Size == R.Size &&
               std::char_traits<CharType>::compare(L.Data, R.Data, L.Size) == 0;
    }

    friend bool operator!=(BasicStringView L, BasicStringView R) noexcept {
        return !(L == R);
    }

    friend bool operator<(BasicStringView L, BasicStringView R) noexcept {
        const size_type Common = L.Size < R.Size ? L.Size : R.Size;
        const int C            = std::char_traits<CharType>::compare(L.Data, R.Data, Common);
        return C < 0 || (C == 0 && L.Size < R.Size);
    }

    friend bool operator<=(BasicStringView L, BasicStringView R) noexcept {
        return !(R < L);
    }

    friend bool operator>(BasicStringView L, BasicStringView R) noexcept {
        return R < L;
    }

    friend bool operator>=(BasicStringView L, BasicStringView R) noexcept {
        return !(L < R);
    }

private:
    static constexpr size_type constLength(const CharType *Str) {
        return *Str != CharType() ? 1 + constLength(Str + 1) : 0;
    }

    const CharType *Data;
    size_type Size;
};

// 模板静态 constexpr 成员按 C++11 规则给出类外定义(避免 odr-use 缺定义)
template<typename CharType>
constexpr typename BasicStringView<CharType>::size_type BasicStringView<CharType>::NPos;

// 常用别名: 引擎主视图为 UTF-8(char 存储, 编码语义由视图层承担)
using StringView   = BasicStringView<char>;
using StringView16 = BasicStringView<char16_t>;
using StringView32 = BasicStringView<char32_t>;
} // namespace infra

#endif //PICTOR_INFRA_STRINGVIEW_HPP
