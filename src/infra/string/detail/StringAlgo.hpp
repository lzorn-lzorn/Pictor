//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_STRINGALGO_HPP
#define PICTOR_INFRA_STRINGALGO_HPP

/**
 * @file StringAlgo.hpp
 * @brief 字符串算法层(infra::string): 对标 Python str 的语义, 返回形态对齐 C++ 零拷贝哲学。
 *
 * 三铁律:
 *  ① 输入: 任意可退化为 StringView 的类型(视图/字符串/定长串/字面量);
 *  ② 输出: 子范围/视图; 只有产生新内容才返回拥有字符串, 且一次分配;
 *  ③ 绝不隐式分配; locale 永不参与; 默认空白集为静态 Unicode 表。
 *
 * 性能底线: 查找/修剪等字节级路径经 StringView 的 char_traits 快路径(char 为 memchr);
 * 码点级路径(空白修剪/填充宽度)才走解码循环。大小写转换当前仅支持 ASCII 折叠,
 * 完整 Unicode 表驱动版本属于独立重表模块(见 devnote 里程碑 M6)。
 */

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <vector>

#include <infra/common/VersionCompatibility.hpp>
#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/StringView.hpp>

namespace infra{
namespace string{
// ---------------------------------------------------------------------------
// 码点计数(内部: 变长编码必须逐码点扫描, O(n))
// ---------------------------------------------------------------------------
namespace string_detail{
template<typename CharType>
inline std::size_t codePointCountOf(BasicStringView<CharType> View) noexcept {
    return View.chars().count();
}

// ASCII 大小写折叠(单单元)
inline char32_t foldAsciiUnit(char32_t Unit) noexcept {
    return Unit >= 'A' && Unit <= 'Z' ? Unit + 32 : Unit;
}

// ---------------------------------------------------------------------------
// 片段类型 → 字符类型推导(供 concatenate 从首个片段推导结果类型)
// ---------------------------------------------------------------------------
template<typename T>
struct CharTypeOf;

template<typename C>
struct CharTypeOf<BasicStringView<C>> {
    using type = C;
};

template<typename C, typename CowPolicy, typename SsoPolicy>
struct CharTypeOf<BasicString<C, CowPolicy, SsoPolicy>> {
    using type = C;
};

template<std::size_t N, typename C>
struct CharTypeOf<FixedString<N, C>> {
    using type = C;
};

template<typename C>
struct CharTypeOf<const C *> {
    using type = C;
};

template<typename C>
struct CharTypeOf<C *> {
    using type = C;
};
} // namespace string_detail

// ---------------------------------------------------------------------------
// concatenate(一次分配拼接, 表达式形态; 对标 StringZilla sz::concatenate)
// ---------------------------------------------------------------------------

/**
 * @brief 一次分配拼接: 计算总长 → 一次分配 → 顺序写入, 零中间临时
 * @tparam FirstFragmentType 首个片段类型(推导结果字符类型)
 * @tparam RestFragmentTypes 其余片段类型
 * @param FirstFragment 首个片段(视图/拥有字符串/定长串/NUL 字面量)
 * @param RestFragments 其余片段(同上, 可混用)
 * @return 拼接结果(拥有); 字符类型由首个片段推导
 * @note 实现复用 BasicString::appendAll(自带自引用防护与一次分配);
 *       原地拼接请直接用 appendAll, 表达式场景用本函数
 *       (如 return concatenate(Prefix, Name, Suffix);)
 */
template<typename FirstFragmentType, typename... RestFragmentTypes>
inline BasicString<typename string_detail::CharTypeOf<typename std::decay<FirstFragmentType>::type>::type>
concatenate(FirstFragmentType &&FirstFragment, RestFragmentTypes &&... RestFragments) {
    typedef typename string_detail::CharTypeOf<
        typename std::decay<FirstFragmentType>::type>::type CharType;
    BasicString<CharType> Result;
    Result.appendAll(BasicStringView<CharType>(static_cast<FirstFragmentType &&>(FirstFragment)),
                     BasicStringView<CharType>(static_cast<RestFragmentTypes &&>(RestFragments))...);
    return Result;
}

/** @brief 零片段拼接: 返回空串(U8String) */
inline BasicString<char> concatenate() {
    return BasicString<char>();
}

// ---------------------------------------------------------------------------
// 修剪(零分配, 返回子视图)
// ---------------------------------------------------------------------------

/**
 * @brief 字符集合匹配器: ASCII 位表快路径 + 非 ASCII 码点线性查找
 * @tparam CharType 底层字符类型
 */
template<typename CharType>
struct CharSetMatcher {
    bool WhitespaceMode;
    bool AsciiBits[128];
    BasicStringView<CharType> Chars;

    /** @return 匹配 Unicode 空白(默认 strip 语义, 无 locale) */
    static CharSetMatcher whitespace() {
        CharSetMatcher M;
        M.WhitespaceMode = true;
        for (std::size_t I = 0; I < 128; ++I) {
            M.AsciiBits[I] = unicode::isWhitespace(static_cast<char32_t>(I));
        }
        M.Chars = BasicStringView<CharType>();
        return M;
    }

    /**
     * @return 匹配视图中的任一码点(集合语义, 同 Python strip(chars))
     */
    static CharSetMatcher fromChars(BasicStringView<CharType> View) {
        CharSetMatcher M;
        M.WhitespaceMode = false;
        for (std::size_t I = 0; I < 128; ++I) {
            M.AsciiBits[I] = false;
        }
        for (typename BasicStringView<CharType>::code_point_range::iterator It = View.chars().begin();
             It != View.chars().end(); ++It) {
            const char32_t CodePoint = *It;
            if (CodePoint < 128) {
                M.AsciiBits[CodePoint] = true;
            }
        }
        M.Chars = View;
        return M;
    }

    NODISCARD bool matches(char32_t CodePoint) const noexcept {
        if (CodePoint < 128) {
            return AsciiBits[CodePoint];
        }
        if (WhitespaceMode) {
            return unicode::isWhitespace(CodePoint);
        }
        for (typename BasicStringView<CharType>::code_point_range::iterator It = Chars.chars().begin();
             It != Chars.chars().end(); ++It) {
            if (*It == CodePoint) {
                return true;
            }
        }
        return false;
    }
};

namespace string_detail{
template<typename CharType>
inline BasicStringView<CharType> stripWith(BasicStringView<CharType> View,
                                           const CharSetMatcher<CharType> &Matcher) noexcept {
    const CharType *Data = View.data();
    const std::size_t N  = View.size();
    std::size_t Start    = 0;
    while (Start < N) {
        std::uint32_t Units      = 0;
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(Data + Start, &Units);
        if (!Matcher.matches(CodePoint)) {
            break;
        }
        Start += Units;
    }
    std::size_t End = N;
    while (End > Start) {
        const CharType *P        = unicode::Advance<CharType>::prev(Data, Data + End);
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(P, nullptr);
        if (!Matcher.matches(CodePoint)) {
            break;
        }
        End = static_cast<std::size_t>(P - Data);
    }
    return BasicStringView<CharType>(Data + Start, End - Start);
}
} // namespace string_detail

/**
 * @brief 去除两端 Unicode 空白(默认集合, 跨平台确定)
 * @param View 输入视图
 * @return 修剪后的子视图(零分配)
 */
template<typename CharType>
inline BasicStringView<CharType> strip(BasicStringView<CharType> View) {
    return string_detail::stripWith(View, CharSetMatcher<CharType>::whitespace());
}

/**
 * @brief 去除两端指定字符集合(码点集合语义)
 * @param View 输入视图
 * @param Chars 待去除的字符集合(任一命中即去除)
 * @return 修剪后的子视图(零分配)
 */
template<typename CharType>
inline BasicStringView<CharType> strip(BasicStringView<CharType> View, BasicStringView<CharType> Chars) {
    return string_detail::stripWith(View, CharSetMatcher<CharType>::fromChars(Chars));
}

/** @brief 去除左端 Unicode 空白(零分配) */
template<typename CharType>
inline BasicStringView<CharType> stripLeft(BasicStringView<CharType> View) {
    const BasicStringView<CharType> Stripped =
        string_detail::stripWith(View, CharSetMatcher<CharType>::whitespace());
    return View.subview(Stripped.data() - View.data());
}

/** @brief 去除右端 Unicode 空白(零分配) */
template<typename CharType>
inline BasicStringView<CharType> stripRight(BasicStringView<CharType> View) {
    const BasicStringView<CharType> Stripped =
        string_detail::stripWith(View, CharSetMatcher<CharType>::whitespace());
    return View.subview(0, Stripped.data() - View.data() + Stripped.size());
}

/**
 * @brief 若以 Prefix 开头则去除之(零分配)
 * @return 去除前缀后的子视图; 不匹配时返回原视图
 */
template<typename CharType>
inline BasicStringView<CharType> removePrefix(BasicStringView<CharType> View, BasicStringView<CharType> Prefix) {
    return View.startsWith(Prefix) ? View.removePrefix(Prefix.size()) : View;
}

/**
 * @brief 若以 Suffix 结尾则去除之(零分配)
 * @return 去除后缀后的子视图; 不匹配时返回原视图
 */
template<typename CharType>
inline BasicStringView<CharType> removeSuffix(BasicStringView<CharType> View, BasicStringView<CharType> Suffix) {
    return View.endsWith(Suffix) ? View.removeSuffix(Suffix.size()) : View;
}

// ---------------------------------------------------------------------------
// trim 族(strip 语义别名: 零分配视图) + trimIf(谓词修剪)
// ---------------------------------------------------------------------------

/** @brief 去除两端 Unicode 空白(零分配; strip 的语义别名) */
template<typename CharType>
inline BasicStringView<CharType> trim(BasicStringView<CharType> View) {
    return strip(View);
}

/** @brief 去除两端指定字符集合(零分配; strip 的语义别名) */
template<typename CharType>
inline BasicStringView<CharType> trim(BasicStringView<CharType> View, BasicStringView<CharType> Chars) {
    return strip(View, Chars);
}

/** @brief 去除左端 Unicode 空白(零分配; stripLeft 的语义别名) */
template<typename CharType>
inline BasicStringView<CharType> trimLeft(BasicStringView<CharType> View) {
    return stripLeft(View);
}

/** @brief 去除右端 Unicode 空白(零分配; stripRight 的语义别名) */
template<typename CharType>
inline BasicStringView<CharType> trimRight(BasicStringView<CharType> View) {
    return stripRight(View);
}

/**
 * @brief 按谓词去除两端(零分配)
 * @tparam CharType 底层字符类型
 * @tparam Predicate 码点谓词类型(char32_t → bool)
 * @param View 输入视图
 * @param Pred 码点谓词; 命中即去除
 * @return 修剪后的子视图
 * @note 谓词按码点调用(解码代价显式化); 例:
 *       trimIf(View, [](char32_t Cp){ return Cp == '-'; })
 */
template<typename CharType, typename Predicate>
inline BasicStringView<CharType> trimIf(BasicStringView<CharType> View, Predicate Pred) {
    const CharType *Data = View.data();
    const std::size_t N  = View.size();
    std::size_t Start    = 0;
    while (Start < N) {
        std::uint32_t Units = 0;
        const char32_t Cp   = unicode::Decoder<CharType>::decode(Data + Start, &Units);
        if (!Pred(Cp)) {
            break;
        }
        Start += Units;
    }
    std::size_t End = N;
    while (End > Start) {
        const CharType *P = unicode::Advance<CharType>::prev(Data, Data + End);
        const char32_t Cp = unicode::Decoder<CharType>::decode(P, nullptr);
        if (!Pred(Cp)) {
            break;
        }
        End = static_cast<std::size_t>(P - Data);
    }
    return BasicStringView<CharType>(Data + Start, End - Start);
}

// ---------------------------------------------------------------------------
// cut 族(拥有: 一次分配, 返回切除后的新字符串; 与 remove* 视图族互补)
// ---------------------------------------------------------------------------

/**
 * @brief 切除 [Pos, Pos+Count) 区间, 返回剩余内容(拥有, 一次分配)
 * @param View 输入视图
 * @param Pos 起始单元偏移; 越界抛 std::out_of_range
 * @param Count 切除单元数; NPos 表示到末尾
 * @return 切除后的字符串; Count 为 0 时返回原内容拷贝
 */
template<typename CharType>
inline BasicString<CharType> cut(BasicStringView<CharType> View,
                                 std::size_t Pos,
                                 std::size_t Count = BasicStringView<CharType>::NPos) {
    if (Pos > View.size()) {
        throw std::out_of_range("string::cut: 起始位置越界");
    }
    const std::size_t CutCount = Count < View.size() - Pos ? Count : View.size() - Pos;
    BasicString<CharType> Result;
    Result.reserve(View.size() - CutCount);
    Result.append(View.subview(0, Pos));
    Result.append(View.subview(Pos + CutCount));
    return Result;
}

/**
 * @brief 若以 Prefix 开头则切除之(拥有, 一次分配; removePrefix 的拥有版)
 * @return 切除前缀后的字符串; 不匹配时返回原内容拷贝
 */
template<typename CharType>
inline BasicString<CharType> cutPrefix(BasicStringView<CharType> View,
                                       BasicStringView<CharType> Prefix) {
    return View.startsWith(Prefix) ? BasicString<CharType>(View.removePrefix(Prefix.size()))
                                   : BasicString<CharType>(View);
}

/**
 * @brief 若以 Suffix 结尾则切除之(拥有, 一次分配; removeSuffix 的拥有版)
 * @return 切除后缀后的字符串; 不匹配时返回原内容拷贝
 */
template<typename CharType>
inline BasicString<CharType> cutSuffix(BasicStringView<CharType> View,
                                       BasicStringView<CharType> Suffix) {
    return View.endsWith(Suffix) ? BasicString<CharType>(View.removeSuffix(Suffix.size()))
                                 : BasicString<CharType>(View);
}

// ---------------------------------------------------------------------------
// partition / rpartition(零分配, 三子视图)
// ---------------------------------------------------------------------------

/**
 * @brief 三分结果: 分隔符前 / 分隔符本身 / 分隔符后
 * @tparam CharType 底层字符类型
 */
template<typename CharType>
struct PartitionResult {
    BasicStringView<CharType> Before;
    BasicStringView<CharType> Separator;
    BasicStringView<CharType> After;
};

/**
 * @brief 首次出现处三分(零分配)
 * @param View 输入视图
 * @param Separator 分隔符
 * @return 未找到时 Before = 全串, Separator/After 为空
 */
template<typename CharType>
inline PartitionResult<CharType> partition(BasicStringView<CharType> View,
                                           BasicStringView<CharType> Separator) {
    PartitionResult<CharType> Result;
    const std::size_t Pos = View.find(Separator);
    if (Pos == BasicStringView<CharType>::NPos) {
        Result.Before = View;
        return Result;
    }
    Result.Before    = View.subview(0, Pos);
    Result.Separator = View.subview(Pos, Separator.size());
    Result.After     = View.subview(Pos + Separator.size());
    return Result;
}

/**
 * @brief 末次出现处三分(零分配)
 * @param View 输入视图
 * @param Separator 分隔符
 * @return 未找到时 After = 全串, Before/Separator 为空
 */
template<typename CharType>
inline PartitionResult<CharType> rpartition(BasicStringView<CharType> View,
                                            BasicStringView<CharType> Separator) {
    PartitionResult<CharType> Result;
    const std::size_t Pos = View.rfind(Separator);
    if (Pos == BasicStringView<CharType>::NPos) {
        Result.After = View;
        return Result;
    }
    Result.Before    = View.subview(0, Pos);
    Result.Separator = View.subview(Pos, Separator.size());
    Result.After     = View.subview(Pos + Separator.size());
    return Result;
}

// ---------------------------------------------------------------------------
// split(惰性视图 + 输出迭代器物化)
// ---------------------------------------------------------------------------

/**
 * @brief 惰性分割视图(零分配): 与 Python str.split(sep) 语义对齐
 * @tparam CharType 底层字符类型
 * @note 多字符分隔符不拥有数据, 调用者保证其生命周期;
 *       单字符模式把分隔符内联在视图对象内; 视图可复制(单字符分隔符在
 *       getSeparatorView() 中按需构造, 不存在自引用)
 */
template<typename CharType>
class SplitView {
public:
    class Iterator {
    public:
        using value_type        = BasicStringView<CharType>;
        using difference_type   = std::ptrdiff_t;
        using pointer           = void;
        using reference         = BasicStringView<CharType>;
        using iterator_category = std::forward_iterator_tag;

        Iterator() noexcept
            : Owner(nullptr),
              RemainingText(),
              CurrentSegment(),
              SplitCount(0),
              PendingTrailingEmpty(false),
              ConsumedAll(false),
              Finished(true) {
        }

        BasicStringView<CharType> operator*() const noexcept {
            return CurrentSegment;
        }

        Iterator &operator++() {
            computeNext();
            return *this;
        }

        Iterator operator++(int) {
            Iterator Copy(*this);
            ++(*this);
            return Copy;
        }

        friend bool operator==(const Iterator &L, const Iterator &R) noexcept {
            if (L.Finished != R.Finished) {
                return false;
            }
            return L.Finished || (L.Owner == R.Owner && L.SplitCount == R.SplitCount &&
                                  L.RemainingText.data() == R.RemainingText.data() &&
                                  L.RemainingText.size() == R.RemainingText.size());
        }

        friend bool operator!=(const Iterator &L, const Iterator &R) noexcept {
            return !(L == R);
        }

    private:
        friend class SplitView;

        // 状态: RemainingText 未消费部分; PendingTrailingEmpty 源以分隔符结尾时补一个空段;
        //       ConsumedAll 内容已全部消费(区分"空源"与"已消费完");
        //       SplitCount 已分割次数; Finished 仅在无法再产出段时置位
        void computeNext() {
            if (Finished) {
                return;
            }
            const BasicStringView<CharType> Separator = Owner->getSeparatorView();
            const int SplitLimit                       = Owner->MaxSplit;
            const bool RetainEmptySegments             = Owner->KeepEmpty;
            for (;;) {
                if (PendingTrailingEmpty) {
                    PendingTrailingEmpty = false;
                    ConsumedAll          = true;
                    CurrentSegment       = BasicStringView<CharType>();
                    if (RetainEmptySegments) {
                        return;
                    }
                    continue; // 空段被跳过 → 下一轮结束
                }
                if (RemainingText.isEmpty()) {
                    if (!ConsumedAll) {
                        // 空源: 产出一个空段(Python: "".split(sep) == [""])
                        ConsumedAll    = true;
                        CurrentSegment = BasicStringView<CharType>();
                        if (RetainEmptySegments) {
                            return;
                        }
                        continue;
                    }
                    Finished = true;
                    return;
                }
                const std::size_t Pos = RemainingText.find(Separator);
                if (Pos != BasicStringView<CharType>::NPos && (SplitLimit < 0 || SplitCount < SplitLimit)) {
                    CurrentSegment = RemainingText.subview(0, Pos);
                    RemainingText  = RemainingText.subview(Pos + Separator.size());
                    ++SplitCount;
                    if (RemainingText.isEmpty()) {
                        PendingTrailingEmpty = true;
                    }
                }
                else {
                    CurrentSegment = RemainingText;
                    RemainingText  = BasicStringView<CharType>();
                    ConsumedAll    = true;
                }
                if (CurrentSegment.isEmpty() && !RetainEmptySegments) {
                    continue;
                }
                return;
            }
        }

        const SplitView *Owner;
        BasicStringView<CharType> RemainingText;
        BasicStringView<CharType> CurrentSegment;
        std::size_t SplitCount;
        bool PendingTrailingEmpty;
        bool ConsumedAll;
        bool Finished;
    };

    using iterator = Iterator;

    /**
     * @brief 构造分割视图(由 splitView 工厂创建)
     * @param InSource 被分割内容(不拥有)
     * @param InSeparator 分隔符(不拥有; 生命周期须覆盖遍历)
     * @param InKeepEmpty 是否保留空段(默认 true, 与 Python split 一致)
     * @param InMaxSplit 最大分割次数; <0 表示不限
     */
    SplitView(BasicStringView<CharType> InSource,
              BasicStringView<CharType> InSeparator,
              bool InKeepEmpty,
              int InMaxSplit)
        : Source(InSource),
          MultiSeparator(InSeparator),
          SingleSeparator(),
          SingleMode(false),
          KeepEmpty(InKeepEmpty),
          MaxSplit(InMaxSplit) {
        if (InSeparator.isEmpty()) {
            throw std::invalid_argument("SplitView: 分隔符不能为空");
        }
    }

    /** @brief 单字符分隔符模式(字符内联于视图) */
    SplitView(BasicStringView<CharType> InSource, CharType InSeparator, bool InKeepEmpty, int InMaxSplit)
        : Source(InSource),
          MultiSeparator(),
          SingleSeparator(InSeparator),
          SingleMode(true),
          KeepEmpty(InKeepEmpty),
          MaxSplit(InMaxSplit) {
    }

    iterator begin() const {
        Iterator It;
        It.Owner              = this;
        It.RemainingText      = Source;
        It.SplitCount         = 0;
        It.PendingTrailingEmpty = false;
        It.ConsumedAll        = false;
        It.Finished           = false;
        It.computeNext();
        return It;
    }

    iterator end() const noexcept {
        return Iterator();
    }

private:
    // 按需构造单字符分隔符视图(避免把自引用存进对象, 保持可复制)
    BasicStringView<CharType> getSeparatorView() const noexcept {
        return SingleMode ? BasicStringView<CharType>(&SingleSeparator, 1) : MultiSeparator;
    }

    BasicStringView<CharType> Source;
    BasicStringView<CharType> MultiSeparator;
    CharType SingleSeparator;
    bool SingleMode;
    bool KeepEmpty;
    int MaxSplit;
};

/**
 * @brief 惰性分割视图工厂(零分配)
 * @param View 被分割内容
 * @param Separator 分隔符(生命周期须覆盖遍历)
 * @param KeepEmpty 是否保留空段(默认 true, 与 Python split 一致)
 * @param MaxSplit 最大分割次数; <0 表示不限
 */
template<typename CharType>
inline SplitView<CharType> splitView(BasicStringView<CharType> View,
                                     BasicStringView<CharType> Separator,
                                     bool KeepEmpty = true,
                                     int MaxSplit   = -1) {
    return SplitView<CharType>(View, Separator, KeepEmpty, MaxSplit);
}

/** @brief 单字符分隔符的惰性分割视图工厂(零分配; 分隔符内联, 无生命周期要求) */
template<typename CharType>
inline SplitView<CharType> splitView(BasicStringView<CharType> View,
                                     CharType Separator,
                                     bool KeepEmpty = true,
                                     int MaxSplit   = -1) {
    return SplitView<CharType>(View, Separator, KeepEmpty, MaxSplit);
}

/**
 * @brief 立即分割并写入输出迭代器(零临时)
 * @param View 被分割内容
 * @param Separator 分隔符
 * @param Out 输出迭代器(*Out++ = BasicStringView<CharType>)
 * @param KeepEmpty 是否保留空段
 * @param MaxSplit 最大分割次数; <0 表示不限
 * @return 推进后的输出迭代器
 */
template<typename CharType, typename OutputIt>
inline OutputIt splitInto(BasicStringView<CharType> View,
                          BasicStringView<CharType> Separator,
                          OutputIt Out,
                          bool KeepEmpty = true,
                          int MaxSplit   = -1) {
    const SplitView<CharType> Parts = splitView(View, Separator, KeepEmpty, MaxSplit);
    for (typename SplitView<CharType>::iterator It = Parts.begin(); It != Parts.end(); ++It) {
        *Out++ = *It;
    }
    return Out;
}

/**
 * @brief 惰性按行分割视图(零分配): 与 Python splitlines 语义对齐
 * @tparam CharType 底层字符类型
 * @note 按 '\n' 分割, 每段去除一个尾部 '\r'; 末尾不产生空段; 空行保留
 */
template<typename CharType>
class SplitLinesView {
public:
    class Iterator {
    public:
        using value_type        = BasicStringView<CharType>;
        using difference_type   = std::ptrdiff_t;
        using pointer           = void;
        using reference         = BasicStringView<CharType>;
        using iterator_category = std::forward_iterator_tag;

        Iterator() noexcept : Owner(nullptr),
                              RemainingText(),
                              CurrentLine(),
                              Finished(true) {
        }

        BasicStringView<CharType> operator*() const noexcept {
            return CurrentLine;
        }

        Iterator &operator++() {
            computeNext();
            return *this;
        }

        Iterator operator++(int) {
            Iterator Copy(*this);
            ++(*this);
            return Copy;
        }

        friend bool operator==(const Iterator &L, const Iterator &R) noexcept {
            if (L.Finished != R.Finished) {
                return false;
            }
            return L.Finished || (L.Owner == R.Owner && L.RemainingText.data() == R.RemainingText.data() &&
                                  L.RemainingText.size() == R.RemainingText.size());
        }

        friend bool operator!=(const Iterator &L, const Iterator &R) noexcept {
            return !(L == R);
        }

    private:
        friend class SplitLinesView;

        void computeNext() {
            if (Finished) {
                return;
            }
            if (RemainingText.isEmpty()) {
                Finished = true; // 无更多行; 末尾换行不产生空行
                return;
            }
            const std::size_t Pos = RemainingText.find(CharType('\n'));
            if (Pos == BasicStringView<CharType>::NPos) {
                CurrentLine  = RemainingText;
                RemainingText = BasicStringView<CharType>();
                // 不置 Finished: 最后一行在下一轮才结束(避免末段丢失)
            }
            else {
                CurrentLine  = RemainingText.subview(0, Pos);
                RemainingText = RemainingText.subview(Pos + 1);
            }
            // 每段去除一个尾部 '\r'(兼容 "\r\n")
            if (!CurrentLine.isEmpty() && CurrentLine.back() == CharType('\r')) {
                CurrentLine = CurrentLine.removeSuffix(1);
            }
        }

        const SplitLinesView *Owner;
        BasicStringView<CharType> RemainingText;
        BasicStringView<CharType> CurrentLine;
        bool Finished;
    };

    using iterator = Iterator;

    explicit SplitLinesView(BasicStringView<CharType> InSource) : Source(InSource) {
    }

    iterator begin() const {
        Iterator It;
        It.Owner        = this;
        It.RemainingText = Source;
        It.Finished      = false;
        It.computeNext();
        return It;
    }

    iterator end() const noexcept {
        return Iterator();
    }

private:
    BasicStringView<CharType> Source;
};

/** @brief 惰性按行分割视图工厂(零分配) */
template<typename CharType>
inline SplitLinesView<CharType> splitLines(BasicStringView<CharType> View) {
    return SplitLinesView<CharType>(View);
}

// ---------------------------------------------------------------------------
// split 族(立即物化: 一次 vector 分配, 元素为零拷贝视图)
//   与惰性 splitView / 输出迭代器 splitInto 构成三层:
//   split/splitView(返回前先看需要哪种) / splitInto(直写目标)
// ---------------------------------------------------------------------------

/**
 * @brief 立即分割(物化视图列表, 一次 vector 分配, 元素零拷贝)
 * @param View 被分割内容
 * @param Separator 分隔符
 * @param KeepEmpty 是否保留空段(默认 true, 与 Python split 一致)
 * @param MaxSplit 最大分割次数(从左计); <0 表示不限
 * @return 段视图列表; 视图指向 View, 生命周期随 View
 */
template<typename CharType>
inline std::vector<BasicStringView<CharType>> split(BasicStringView<CharType> View,
                                                    BasicStringView<CharType> Separator,
                                                    bool KeepEmpty = true,
                                                    int MaxSplit   = -1) {
    const SplitView<CharType> Parts = splitView(View, Separator, KeepEmpty, MaxSplit);
    std::size_t Count               = 0;
    for (typename SplitView<CharType>::iterator It = Parts.begin(); It != Parts.end(); ++It) {
        ++Count;
    }
    std::vector<BasicStringView<CharType>> Result;
    Result.reserve(Count);
    for (typename SplitView<CharType>::iterator It = Parts.begin(); It != Parts.end(); ++It) {
        Result.push_back(*It);
    }
    return Result;
}

/** @brief 单字符分隔符的立即分割(语义同多字符版) */
template<typename CharType>
inline std::vector<BasicStringView<CharType>> split(BasicStringView<CharType> View,
                                                    CharType Separator,
                                                    bool KeepEmpty = true,
                                                    int MaxSplit   = -1) {
    const SplitView<CharType> Parts = splitView(View, Separator, KeepEmpty, MaxSplit);
    std::size_t Count               = 0;
    for (typename SplitView<CharType>::iterator It = Parts.begin(); It != Parts.end(); ++It) {
        ++Count;
    }
    std::vector<BasicStringView<CharType>> Result;
    Result.reserve(Count);
    for (typename SplitView<CharType>::iterator It = Parts.begin(); It != Parts.end(); ++It) {
        Result.push_back(*It);
    }
    return Result;
}

/**
 * @brief 多字符分隔符的从右分割(Python rsplit 语义: MaxSplit 从右计, 结果仍从左到右排列)
 * @param View 被分割内容
 * @param Separator 分隔符
 * @param KeepEmpty 是否保留空段(默认 true)
 * @param MaxSplit 最大分割次数(从右计); <0 表示不限(等价 split)
 * @return 段视图列表
 * @note 多字符版在前: 单字符版转发到本重载(两阶段查找要求被调用者先声明)
 */
template<typename CharType>
inline std::vector<BasicStringView<CharType>> rsplit(BasicStringView<CharType> View,
                                                     BasicStringView<CharType> Separator,
                                                     bool KeepEmpty = true,
                                                     int MaxSplit   = -1) {
    if (MaxSplit < 0) {
        return split(View, Separator, KeepEmpty, MaxSplit);
    }
    // 从右向左定位至多 MaxSplit 个切点; RightPieces 逆序收集右侧片段
    std::vector<BasicStringView<CharType>> RightPieces;
    std::size_t RegionEnd = View.size(); // 未处理区域的右界(排除)
    int SplitCount        = 0;
    while (SplitCount < MaxSplit && RegionEnd >= Separator.size()) {
        const std::size_t Pos = View.rfind(Separator, RegionEnd - Separator.size());
        if (Pos == BasicStringView<CharType>::NPos) {
            break;
        }
        RightPieces.push_back(View.subview(Pos + Separator.size(), RegionEnd - Pos - Separator.size()));
        RegionEnd = Pos;
        ++SplitCount;
    }
    std::vector<BasicStringView<CharType>> Result;
    Result.reserve(RightPieces.size() + 1);
    Result.push_back(View.subview(0, RegionEnd)); // 头段(未被分割的剩余)
    for (typename std::vector<BasicStringView<CharType>>::reverse_iterator It = RightPieces.rbegin();
         It != RightPieces.rend(); ++It) {
        Result.push_back(*It);
    }
    if (KeepEmpty) {
        return Result;
    }
    std::vector<BasicStringView<CharType>> Filtered;
    Filtered.reserve(Result.size());
    for (typename std::vector<BasicStringView<CharType>>::iterator It = Result.begin();
         It != Result.end(); ++It) {
        if (!It->isEmpty()) {
            Filtered.push_back(*It);
        }
    }
    return Filtered;
}

/** @brief 单字符分隔符的从右分割(语义同多字符版) */
template<typename CharType>
inline std::vector<BasicStringView<CharType>> rsplit(BasicStringView<CharType> View,
                                                     CharType Separator,
                                                     bool KeepEmpty = true,
                                                     int MaxSplit   = -1) {
    return rsplit(View, BasicStringView<CharType>(&Separator, 1), KeepEmpty, MaxSplit);
}

/**
 * @brief 按空白连续段分割(Python str.split() 无参数语义: 空白为 Unicode 空白集,
 *        空段永不产生; 前导/尾随空白被吸收)
 * @param View 被分割内容
 * @param MaxSplit 最大分割次数(从左计); <0 表示不限
 * @return 段视图列表
 * @note MaxSplit 用尽后, 剩余原文(含内部空白)整体并入末段, 与 Python 一致
 */
template<typename CharType>
inline std::vector<BasicStringView<CharType>> splitWhitespace(BasicStringView<CharType> View,
                                                              int MaxSplit = -1) {
    std::vector<BasicStringView<CharType>> Result;
    const CharType *Data = View.data();
    const std::size_t N  = View.size();
    std::size_t I        = 0;
    while (I < N) {
        // 跳过空白连续段
        while (I < N) {
            std::uint32_t Units = 0;
            const char32_t Cp   = unicode::Decoder<CharType>::decode(Data + I, &Units);
            if (!unicode::isWhitespace(Cp)) {
                break;
            }
            I += Units;
        }
        if (I >= N) {
            break;
        }
        const std::size_t SegmentStart = I;
        // 扫描到下一个空白
        while (I < N) {
            std::uint32_t Units = 0;
            const char32_t Cp   = unicode::Decoder<CharType>::decode(Data + I, &Units);
            if (unicode::isWhitespace(Cp)) {
                break;
            }
            I += Units;
        }
        Result.push_back(View.subview(SegmentStart, I - SegmentStart));
        if (MaxSplit >= 0 && static_cast<int>(Result.size()) > MaxSplit) {
            // 已做满 MaxSplit 次分割: 剩余原文(含内部空白)整体并入末段
            Result.back() = View.subview(SegmentStart, N - SegmentStart);
            break;
        }
    }
    return Result;
}

/**
 * @brief 立即按行分割(物化视图列表; 语义同 splitLines: 按 '\n', 吸收单个 '\r',
 *        末尾不产生空行, 空行保留)
 * @param View 被分割内容
 * @return 行视图列表
 */
template<typename CharType>
inline std::vector<BasicStringView<CharType>> lines(BasicStringView<CharType> View) {
    const SplitLinesView<CharType> Parts = splitLines(View);
    std::size_t Count                    = 0;
    for (typename SplitLinesView<CharType>::iterator It = Parts.begin(); It != Parts.end(); ++It) {
        ++Count;
    }
    std::vector<BasicStringView<CharType>> Result;
    Result.reserve(Count);
    for (typename SplitLinesView<CharType>::iterator It = Parts.begin(); It != Parts.end(); ++It) {
        Result.push_back(*It);
    }
    return Result;
}

// ---------------------------------------------------------------------------
// join(输出迭代器零分配 / 物化版一次分配)
// ---------------------------------------------------------------------------

/**
 * @brief 拼接片段并写入输出迭代器(零分配)
 * @param Parts 前向可重复遍历的片段范围, 元素可退化为 BasicStringView<CharType>
 * @param Out 输出迭代器
 * @param Separator 分隔符
 * @return 推进后的输出迭代器
 */
template<typename CharType, typename RangeOfViews, typename OutputIt>
inline OutputIt joinInto(const RangeOfViews &Parts, OutputIt Out, BasicStringView<CharType> Separator) {
    bool First = true;
    for (auto It = std::begin(Parts); It != std::end(Parts); ++It) {
        if (!First) {
            for (std::size_t I = 0; I < Separator.size(); ++I) {
                *Out++ = Separator[I];
            }
        }
        const BasicStringView<CharType> Part = *It;
        for (std::size_t I = 0; I < Part.size(); ++I) {
            *Out++ = Part[I];
        }
        First = false;
    }
    return Out;
}

/**
 * @brief 物化拼接(一次分配)
 * @param Parts 前向可重复遍历的片段范围, 元素可退化为 BasicStringView<CharType>
 * @param Separator 分隔符
 * @return 拼接结果(拥有)
 */
template<typename CharType, typename RangeOfViews>
inline BasicString<CharType> join(const RangeOfViews &Parts, BasicStringView<CharType> Separator) {
    std::size_t Total = 0;
    std::size_t Count = 0;
    for (auto It = std::begin(Parts); It != std::end(Parts); ++It) {
        Total += BasicStringView<CharType>(*It).size();
        ++Count;
    }
    if (Count > 0) {
        Total += Separator.size() * (Count - 1);
    }
    BasicString<CharType> Result;
    Result.reserve(Total);
    bool First = true;
    for (auto It = std::begin(Parts); It != std::end(Parts); ++It) {
        if (!First) {
            Result.append(Separator);
        }
        Result.append(BasicStringView<CharType>(*It));
        First = false;
    }
    return Result;
}

// ---------------------------------------------------------------------------
// 替换(拥有, 一次分配)
// ---------------------------------------------------------------------------

/**
 * @brief 替换所有非重叠匹配(Python str.replace 语义)
 * @param View 输入视图
 * @param From 被替换子串; 不能为空(抛 std::invalid_argument)
 * @param To 替换内容
 * @param MaxReplace 最大替换次数; 默认不限制
 * @return 替换结果(拥有; 无匹配时也返回拷贝)
 */
template<typename CharType>
inline BasicString<CharType> replace(BasicStringView<CharType> View,
                                     BasicStringView<CharType> From,
                                     BasicStringView<CharType> To,
                                     std::size_t MaxReplace = static_cast<std::size_t>(-1)) {
    if (From.isEmpty()) {
        throw std::invalid_argument("string::replace: From 不能为空");
    }
    std::size_t Occurrences = 0;
    std::size_t Pos         = 0;
    while (Occurrences < MaxReplace) {
        const std::size_t P = View.find(From, Pos);
        if (P == BasicStringView<CharType>::NPos) {
            break;
        }
        ++Occurrences;
        Pos = P + From.size();
    }
    if (Occurrences == 0) {
        return BasicString<CharType>(View);
    }
    BasicString<CharType> Result;
    if (To.size() > From.size()) {
        Result.reserve(View.size() + Occurrences * (To.size() - From.size()));
    }
    else {
        Result.reserve(View.size());
    }
    Pos              = 0;
    std::size_t Done = 0;
    while (Done < Occurrences) {
        const std::size_t P = View.find(From, Pos);
        Result.append(View.subview(Pos, P - Pos));
        Result.append(To);
        Pos = P + From.size();
        ++Done;
    }
    Result.append(View.subview(Pos));
    return Result;
}

// ---------------------------------------------------------------------------
// 填充(拥有, 一次分配; 宽度按码点数, 与 Python 一致)
// ---------------------------------------------------------------------------

/**
 * @brief 左填充
 * @param View 输入视图
 * @param Width 目标码点宽度; 已够宽时原样返回
 * @param Fill 填充字符(必须是完整码点, UTF-16 下不得为半代理)
 */
template<typename CharType>
inline BasicString<CharType> padLeft(BasicStringView<CharType> View,
                                     std::size_t Width,
                                     CharType Fill = CharType(' ')) {
    const std::size_t CodePoints = string_detail::codePointCountOf(View);
    if (Width <= CodePoints) {
        return BasicString<CharType>(View);
    }
    char32_t FillCodePoint = unicode::Decoder<CharType>::decode(&Fill, nullptr);
    CharType FillBuffer[4];
    const std::uint32_t FillUnits = unicode::Encoder<CharType>::encode(FillCodePoint, FillBuffer);
    const std::size_t FillCount   = Width - CodePoints;
    BasicString<CharType> Result;
    Result.reserve(View.size() + FillCount * FillUnits);
    Result.append(FillCount, Fill);
    Result.append(View);
    return Result;
}

/** @brief 右填充(语义同 padLeft) */
template<typename CharType>
inline BasicString<CharType> padRight(BasicStringView<CharType> View,
                                      std::size_t Width,
                                      CharType Fill = CharType(' ')) {
    const std::size_t CodePoints = string_detail::codePointCountOf(View);
    if (Width <= CodePoints) {
        return BasicString<CharType>(View);
    }
    const std::size_t FillCount = Width - CodePoints;
    BasicString<CharType> Result;
    Result.reserve(View.size() + FillCount);
    Result.append(View);
    Result.append(FillCount, Fill);
    return Result;
}

/**
 * @brief 居中填充(余量放右侧, 与 Python str.center 一致)
 * @param View 输入视图
 * @param Width 目标码点宽度
 * @param Fill 填充字符
 */
template<typename CharType>
inline BasicString<CharType> padCenter(BasicStringView<CharType> View,
                                       std::size_t Width,
                                       CharType Fill = CharType(' ')) {
    const std::size_t CodePoints = string_detail::codePointCountOf(View);
    if (Width <= CodePoints) {
        return BasicString<CharType>(View);
    }
    const std::size_t Total = Width - CodePoints;
    const std::size_t Left  = Total / 2;
    const std::size_t Right = Total - Left;
    BasicString<CharType> Result;
    Result.reserve(View.size() + Total);
    Result.append(Left, Fill);
    Result.append(View);
    Result.append(Right, Fill);
    return Result;
}

/**
 * @brief 制表符展开(Python str.expandtabs 语义: 列宽按码点计)
 * @param View 输入视图
 * @param TabWidth 制表位宽度
 */
template<typename CharType>
inline BasicString<CharType> expandTabs(BasicStringView<CharType> View, std::size_t TabWidth = 8) {
    if (!View.contains(CharType('\t'))) {
        return BasicString<CharType>(View);
    }
    BasicString<CharType> Result;
    Result.reserve(View.size());
    std::size_t Column = 0;
    for (typename BasicStringView<CharType>::code_point_range::iterator It = View.chars().begin();
         It != View.chars().end(); ++It) {
        const char32_t CodePoint = *It;
        if (CodePoint == '\t') {
            const std::size_t Spaces = TabWidth - Column % TabWidth;
            Result.append(Spaces, CharType(' '));
            Column += Spaces;
        }
        else {
            CharType Buffer[4];
            const std::uint32_t Units = unicode::Encoder<CharType>::encode(CodePoint, Buffer);
            Result.append(Buffer, Units);
            ++Column;
        }
    }
    return Result;
}

/**
 * @brief 零填充(Python str.zfill 语义: 符号前置)
 * @param View 输入视图
 * @param Width 目标码点宽度
 */
template<typename CharType>
inline BasicString<CharType> zfill(BasicStringView<CharType> View, std::size_t Width) {
    const std::size_t CodePoints = string_detail::codePointCountOf(View);
    if (Width <= CodePoints) {
        return BasicString<CharType>(View);
    }
    std::size_t SignUnits = 0;
    if (!View.isEmpty()) {
        const char32_t First = unicode::Decoder<CharType>::decode(View.data(), nullptr);
        if (First == '+' || First == '-') {
            SignUnits = 1; // ASCII 符号恒 1 单元
        }
    }
    BasicString<CharType> Result;
    Result.reserve(View.size() + (Width - CodePoints));
    Result.append(View.subview(0, SignUnits));
    Result.append(Width - CodePoints, CharType('0'));
    Result.append(View.subview(SignUnits));
    return Result;
}

// ---------------------------------------------------------------------------
// ASCII 大小写(仅 A-Z/a-z 折叠; 完整 Unicode 表驱动版本属独立重表模块)
// ---------------------------------------------------------------------------

/** @brief 转小写(仅 ASCII 折叠, 其余码点原样保留) */
template<typename CharType>
inline BasicString<CharType> toLowerAscii(BasicStringView<CharType> View) {
    BasicString<CharType> Result(View);
    CharType *P = Result.data();
    for (std::size_t I = 0; I < Result.size(); ++I) {
        const auto Unit = static_cast<char32_t>(static_cast<std::make_unsigned<CharType>::type>(P[I]));
        if (Unit >= 'A' && Unit <= 'Z') {
            P[I] = static_cast<CharType>(Unit + 32);
        }
    }
    return Result;
}

/** @brief 转大写(仅 ASCII 折叠, 其余码点原样保留) */
template<typename CharType>
inline BasicString<CharType> toUpperAscii(BasicStringView<CharType> View) {
    BasicString<CharType> Result(View);
    CharType *P = Result.data();
    for (std::size_t I = 0; I < Result.size(); ++I) {
        const auto Unit = static_cast<char32_t>(static_cast<std::make_unsigned<CharType>::type>(P[I]));
        if (Unit >= 'a' && Unit <= 'z') {
            P[I] = static_cast<CharType>(Unit - 32);
        }
    }
    return Result;
}

// ---------------------------------------------------------------------------
// 大小写不敏感比较(ASCII 折叠, 逐单元)
// ---------------------------------------------------------------------------

/** @return 忽略 ASCII 大小写后是否相等(码点/单元逐一折叠比较) */
template<typename CharType>
inline bool equalsCaseInsensitive(BasicStringView<CharType> L, BasicStringView<CharType> R) noexcept {
    if (L.size() != R.size()) {
        return false;
    }
    for (std::size_t I = 0; I < L.size(); ++I) {
        const char32_t A = string_detail::foldAsciiUnit(static_cast<char32_t>(static_cast<std::make_unsigned<CharType>::type>(L[I])));
        const char32_t B = string_detail::foldAsciiUnit(static_cast<char32_t>(static_cast<std::make_unsigned<CharType>::type>(R[I])));
        if (A != B) {
            return false;
        }
    }
    return true;
}

/**
 * @brief 忽略 ASCII 大小写的序比较
 * @return <0 表示 L 在 R 前, >0 表示 L 在 R 后, 0 表示相等(折叠后单元序)
 */
template<typename CharType>
inline int compareCaseInsensitive(BasicStringView<CharType> L, BasicStringView<CharType> R) noexcept {
    const std::size_t Common = L.size() < R.size() ? L.size() : R.size();
    for (std::size_t I = 0; I < Common; ++I) {
        const char32_t A = string_detail::foldAsciiUnit(static_cast<char32_t>(static_cast<std::make_unsigned<CharType>::type>(L[I])));
        const char32_t B = string_detail::foldAsciiUnit(static_cast<char32_t>(static_cast<std::make_unsigned<CharType>::type>(R[I])));
        if (A != B) {
            return A < B ? -1 : 1;
        }
    }
    if (L.size() != R.size()) {
        return L.size() < R.size() ? -1 : 1;
    }
    return 0;
}
} // namespace string
} // namespace infra

#endif //PICTOR_INFRA_STRINGALGO_HPP
