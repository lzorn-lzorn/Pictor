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

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include <infra/string/BasicString.hpp>
#include <infra/string/StringView.hpp>
#include <infra/string/Unicode.hpp>
#include <infra/common/Exception.hpp>

namespace infra{

// 前向声明: CharTypeOf 对 FixedString 的特化需要其声明, 使本头可独立包含、
// 不再依赖 String.hpp 的包含顺序(完整定义见 infra/string/FixedString.hpp;
// 此处刻意不重复默认模板实参, 避免与完整定义冲突).
template<std::size_t N, typename CharType>
class FixedString;

namespace string{
// ---------------------------------------------------------------------------
// 码点计数(内部: 变长编码必须逐码点扫描, O(n))
// ---------------------------------------------------------------------------
namespace impl{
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
} // namespace impl

// ---------------------------------------------------------------------------
// concatenate(一次分配拼接, 表达式形态; 对标 StringZilla sz::concatenate)
// ---------------------------------------------------------------------------

/**
 * @brief 一次分配拼接: 其不会有中间的临时对象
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
inline BasicString<typename impl::CharTypeOf<std::decay_t<FirstFragmentType>>::type>
concatenate(FirstFragmentType &&FirstFragment, RestFragmentTypes &&... RestFragments) {
    using CharType = typename impl::CharTypeOf<std::decay_t<FirstFragmentType>>::type;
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
        for (bool &Bit : M.AsciiBits) {
            Bit = false;
        }
        for (const char32_t CodePoint : View.chars()) {
            if (CodePoint < 128) {
                M.AsciiBits[CodePoint] = true;
            }
        }
        M.Chars = View;
        return M;
    }

    [[nodiscard]] bool matches(char32_t CodePoint) const noexcept {
        if (CodePoint < 128) {
            return AsciiBits[CodePoint];
        }
        if (WhitespaceMode) {
            return unicode::isWhitespace(CodePoint);
        }
        for (const char32_t C : Chars.chars()) {
            if (C == CodePoint) {
                return true;
            }
        }
        return false;
    }
};

namespace impl{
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
} // namespace impl

/**
 * @brief 去除两端 Unicode 空白(默认集合, 跨平台确定)
 * @param View 输入视图
 * @return 修剪后的子视图(零分配)
 */
template<typename CharType>
inline BasicStringView<CharType> strip(BasicStringView<CharType> View) {
    return impl::stripWith(View, CharSetMatcher<CharType>::whitespace());
}

/**
 * @brief 去除两端指定字符集合(码点集合语义)
 * @param View 输入视图
 * @param Chars 待去除的字符集合(任一命中即去除)
 * @return 修剪后的子视图(零分配)
 */
template<typename CharType>
inline BasicStringView<CharType> strip(BasicStringView<CharType> View, BasicStringView<CharType> Chars) {
    return impl::stripWith(View, CharSetMatcher<CharType>::fromChars(Chars));
}

/** @brief 去除左端 Unicode 空白(零分配) */
template<typename CharType>
inline BasicStringView<CharType> stripLeft(BasicStringView<CharType> View) {
    const BasicStringView<CharType> Stripped =
        impl::stripWith(View, CharSetMatcher<CharType>::whitespace());
    return View.subview(Stripped.data() - View.data());
}

/** @brief 去除右端 Unicode 空白(零分配) */
template<typename CharType>
inline BasicStringView<CharType> stripRight(BasicStringView<CharType> View) {
    // 独立右端修剪: 全空白输入时 End 收缩到 0 → 返回空视图.
    // (此前复用 stripWith: 全空白时其结果为 Data+N 的零长视图,
    //  subview(0, N + 0) 会把原串整体退回, 违背空串语义.)
    const CharType *Data = View.data();
    std::size_t End      = View.size();
    while (End > 0) {
        const CharType *P        = unicode::Advance<CharType>::prev(Data, Data + End);
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(P, nullptr);
        if (!CharSetMatcher<CharType>::whitespace().matches(CodePoint)) {
            break;
        }
        End = static_cast<std::size_t>(P - Data);
    }
    return View.subview(0, End);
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
        throwOutOfRangeException("string::cut: 起始位置越界");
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
// split(通用 Delimiter 契约 + 三层输出形态: 惰性视图 / 直写迭代器 / 物化)

/**
 * @brief 分隔符的一次匹配: 起点偏移 + 匹配宽度(码元数, 用于跳过)
 */
struct SplitMatch {
    size_t Offset = 0;
    size_t Width  = 0;
};

/**
 * @brief 切分选项: 聚合全部 Python 语义
 * @param KeepEmpty 是否保留空段(默认 true, 与 Python str.split(sep) 一致)
 * @param MaxSplit 最大分割次数; <0 表示不限
 * @param FromRight true 等价 rsplit: MaxSplit 从右计, 结果仍从左到右
 */
struct SplitOptions {
    bool KeepEmpty = true;
    int32_t MaxSplit = -1;
    bool FromRight = false;
};

/**
 * @brief 分隔符契约: 在 View 内定位下一次/上一次匹配
 * @tparam DelimiterType 分隔符类型(见 bySubstring/byAnyOf/byWhitespace/byPredicate)
 * @tparam CharType 底层字符类型
 * @note find/rfind 返回 std::nullopt 表示无匹配; 引擎只消费 {Offset, Width},
 *       码点正确性由各适配器负责
 */
template<typename DelimiterType, typename CharType>
concept Delimiter =
    requires(const DelimiterType &Delim, BasicStringView<CharType> View) {
        { Delim.find(View) } -> std::convertible_to<std::optional<SplitMatch>>;
        { Delim.rfind(View) } -> std::convertible_to<std::optional<SplitMatch>>;
    };

namespace impl{

// 前向声明: 从右切分在无限次时退化为从左切分
template<typename CharType, Delimiter<CharType> DelimiterType, typename SinkType>
    requires std::invocable<SinkType &, BasicStringView<CharType>>
void splitForEach(BasicStringView<CharType> View, const DelimiterType &Delim,
                  SinkType Sink, SplitOptions Options = {});

/** @brief 查找首个命中谓词的码点(码点级扫描; 引擎的通用匹配原语) */
template<typename CharType, typename MatcherType>
std::optional<SplitMatch> findFirstMatchingCodePoint(BasicStringView<CharType> View,
                                                     const MatcherType &Matcher) {
    size_t Offset = 0;
    while (Offset < View.size()) {
        uint32_t Units = 0;
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(View.data() + Offset, &Units);
        if (Matcher(CodePoint)) {
            return SplitMatch{Offset, Units};
        }
        Offset += Units;
    }
    return std::nullopt;
}

/** @brief 查找末个命中谓词的码点(自右向左码点级扫描) */
template<typename CharType, typename MatcherType>
std::optional<SplitMatch> findLastMatchingCodePoint(BasicStringView<CharType> View,
                                                    const MatcherType &Matcher) {
    const CharType *Cursor = View.data() + View.size();
    while (Cursor > View.data()) {
        const CharType *Prev = unicode::Advance<CharType>::prev(View.data(), Cursor);
        uint32_t Units = 0;
        const char32_t CodePoint = unicode::Decoder<CharType>::decode(Prev, &Units);
        if (Matcher(CodePoint)) {
            return SplitMatch{static_cast<size_t>(Prev - View.data()), Units};
        }
        Cursor = Prev;
    }
    return std::nullopt;
}

/**
 * @brief 从右切分的核心: 两阶段(先自右向左收集右侧片段, 再按从左到右发射)
 * @note rsplit 天然需要缓冲(至多 MaxSplit 段); 其余情况零分配
 */
template<typename CharType, Delimiter<CharType> DelimiterType, typename SinkType>
    requires std::invocable<SinkType &, BasicStringView<CharType>>
void splitForEachFromRight(BasicStringView<CharType> View, const DelimiterType &Delim,
                           SinkType Sink, SplitOptions Options) {
    if (Options.MaxSplit < 0) {
        splitForEach(View, Delim, Sink, SplitOptions{Options.KeepEmpty, Options.MaxSplit, false});
        return;
    }
    std::vector<BasicStringView<CharType>> RightPieces;
    BasicStringView<CharType> Region = View;
    int32_t SplitCount = 0;
    while (SplitCount < Options.MaxSplit) {
        const std::optional<SplitMatch> Match = Delim.rfind(Region);
        if (!Match.has_value()) {
            break;
        }
        RightPieces.push_back(Region.subview(Match->Offset + Match->Width));
        Region = Region.subview(0, Match->Offset);
        ++SplitCount;
    }
    if (Options.KeepEmpty || !Region.isEmpty()) {
        Sink(Region);
    }
    for (auto Piece = RightPieces.rbegin(); Piece != RightPieces.rend(); ++Piece) {
        if (Options.KeepEmpty || !Piece->isEmpty()) {
            Sink(*Piece);
        }
    }
}

/**
 * @brief 切分核心: 逐段向 Sink 发射视图(零分配, 零临时; KeepEmpty 内联判定)
 * @param Sink 逐段回调(BasicStringView<CharType>)
 * @note 覆盖空源/尾随空段/连续分隔符折叠; MaxSplit 用尽后剩余原文(含分隔符)
 *       整体并入末段, 与 Python 一致
 */
template<typename CharType, Delimiter<CharType> DelimiterType, typename SinkType>
    requires std::invocable<SinkType &, BasicStringView<CharType>>
void splitForEach(BasicStringView<CharType> View, const DelimiterType &Delim,
                  SinkType Sink, SplitOptions Options) {
    if (Options.FromRight) {
        splitForEachFromRight(View, Delim, Sink, Options);
        return;
    }
    BasicStringView<CharType> Remaining = View;
    int32_t SplitCount = 0;
    for (;;) {
        const std::optional<SplitMatch> Match = Delim.find(Remaining);
        const bool ShouldSplit = Match.has_value() &&
                                 (Options.MaxSplit < 0 || SplitCount < Options.MaxSplit);
        const BasicStringView<CharType> Segment =
            ShouldSplit ? Remaining.subview(0, Match->Offset) : Remaining;
        if (Options.KeepEmpty || !Segment.isEmpty()) {
            Sink(Segment);
        }
        if (!ShouldSplit) {
            break;
        }
        Remaining = Remaining.subview(Match->Offset + Match->Width);
        ++SplitCount;
    }
}

} // namespace impl

/**
 * @brief 单字符分隔符(单元级 char_traits 快路径)
 */
template<typename CharType>
struct SingleCharDelimiter {
    CharType Separator;

    std::optional<SplitMatch> find(BasicStringView<CharType> View) const noexcept {
        const size_t Pos = View.find(Separator);
        if (Pos == BasicStringView<CharType>::NPos) {
            return std::nullopt;
        }
        return SplitMatch{Pos, 1};
    }

    std::optional<SplitMatch> rfind(BasicStringView<CharType> View) const noexcept {
        const size_t Pos = View.rfind(Separator);
        if (Pos == BasicStringView<CharType>::NPos) {
            return std::nullopt;
        }
        return SplitMatch{Pos, 1};
    }
};

/**
 * @brief 子串分隔符(多字符)
 * @note 不拥有 Separator, 调用者保证其生命周期覆盖遍历
 */
template<typename CharType>
struct SubstringDelimiter {
    BasicStringView<CharType> Separator;

    std::optional<SplitMatch> find(BasicStringView<CharType> View) const {
        if (Separator.isEmpty()) {
            throwInvalidArgumentException("SubstringDelimiter: 分隔符不能为空");
        }
        const size_t Pos = View.find(Separator);
        if (Pos == BasicStringView<CharType>::NPos) {
            return std::nullopt;
        }
        return SplitMatch{Pos, Separator.size()};
    }

    std::optional<SplitMatch> rfind(BasicStringView<CharType> View) const {
        if (Separator.isEmpty()) {
            throwInvalidArgumentException("SubstringDelimiter: 分隔符不能为空");
        }
        const size_t Pos = View.rfind(Separator);
        if (Pos == BasicStringView<CharType>::NPos) {
            return std::nullopt;
        }
        return SplitMatch{Pos, Separator.size()};
    }
};

/**
 * @brief 字符集合分隔符(任一命中即切; 复用 CharSetMatcher: ASCII 位表 + 非 ASCII 码点)
 * @note 不拥有 Chars, 调用者保证其生命周期覆盖遍历(字面量无此顾虑)
 */
template<typename CharType>
struct CharSetDelimiter {
    CharSetMatcher<CharType> Matcher;

    std::optional<SplitMatch> find(BasicStringView<CharType> View) const noexcept {
        return impl::findFirstMatchingCodePoint(View, [this](char32_t CodePoint) {
            return Matcher.matches(CodePoint);
        });
    }

    std::optional<SplitMatch> rfind(BasicStringView<CharType> View) const noexcept {
        return impl::findLastMatchingCodePoint(View, [this](char32_t CodePoint) {
            return Matcher.matches(CodePoint);
        });
    }
};

/**
 * @brief 变参字符集合分隔符(分隔符内联存储, 自含无生命周期要求)
 * @tparam CharType 底层字符类型(与全部变参同型)
 * @tparam CharTypes 变参字符类型
 */
template<typename CharType, typename... CharTypes>
    requires (std::same_as<CharTypes, CharType> && ...)
struct VariadicCharSetDelimiter {
    CharType Separators[1 + sizeof...(CharTypes)];

    std::optional<SplitMatch> find(BasicStringView<CharType> View) const noexcept {
        return impl::findFirstMatchingCodePoint(View, [this](char32_t CodePoint) {
            for (CharType const Separator : Separators) {
                if (CodePoint == static_cast<char32_t>(
                                     static_cast<std::make_unsigned_t<CharType>>(Separator))) {
                    return true;
                }
            }
            return false;
        });
    }

    std::optional<SplitMatch> rfind(BasicStringView<CharType> View) const noexcept {
        return impl::findLastMatchingCodePoint(View, [this](char32_t CodePoint) {
            for (CharType const Separator : Separators) {
                if (CodePoint == static_cast<char32_t>(
                                     static_cast<std::make_unsigned_t<CharType>>(Separator))) {
                    return true;
                }
            }
            return false;
        });
    }
};

/**
 * @brief 码点谓词分隔符(任意自定义逻辑的兜底)
 * @tparam PredicateType 谓词类型(char32_t -> bool, 须 const 可调用)
 */
template<typename CharType, typename PredicateType>
struct PredicateDelimiter {
    PredicateType Pred;

    std::optional<SplitMatch> find(BasicStringView<CharType> View) const {
        return impl::findFirstMatchingCodePoint(View, Pred);
    }

    std::optional<SplitMatch> rfind(BasicStringView<CharType> View) const {
        return impl::findLastMatchingCodePoint(View, Pred);
    }
};

/** @brief Unicode 空白分隔符(Python str.split() 无参数语义) */
template<typename CharType>
using WhitespaceDelimiter = PredicateDelimiter<CharType, bool (*)(char32_t) noexcept>;

/**
 * @brief 构造单字符分隔符(裸 CharType 语法糖的直接形式)
 */
template<typename CharType>
SingleCharDelimiter<CharType> byChar(CharType Separator) noexcept {
    return SingleCharDelimiter<CharType>{Separator};
}

/**
 * @brief 构造子串分隔符
 * @param Separator 分隔子串; 不能为空(否则抛 std::invalid_argument)
 */
template<typename CharType>
SubstringDelimiter<CharType> bySubstring(BasicStringView<CharType> Separator) {
    if (Separator.isEmpty()) {
        throwInvalidArgumentException("string::bySubstring: 分隔符不能为空");
    }
    return SubstringDelimiter<CharType>{Separator};
}

/**
 * @brief 构造字符集合分隔符(不拥有 Chars, 生命周期须覆盖遍历)
 */
template<typename CharType>
CharSetDelimiter<CharType> byAnyOf(BasicStringView<CharType> Chars) noexcept {
    return CharSetDelimiter<CharType>{CharSetMatcher<CharType>::fromChars(Chars)};
}

/**
 * @brief 构造字符集合分隔符(C 串形态, 语义同视图形态)
 */
template<typename CharType>
CharSetDelimiter<CharType> byAnyOf(const CharType *Chars) noexcept {
    return byAnyOf(BasicStringView<CharType>(Chars));
}

/**
 * @brief 构造字符集合分隔符(变参形态, 字符内联存储)
 * @note 例: byAnyOf(',', ';'); 多字符集合请用视图形态 byAnyOf(",;"_sv)
 */
template<typename FirstCharType, typename... RestCharTypes>
    requires (std::same_as<RestCharTypes, FirstCharType> && ...) &&
             (std::same_as<FirstCharType, char> || std::same_as<FirstCharType, char16_t> ||
              std::same_as<FirstCharType, char32_t>)
VariadicCharSetDelimiter<FirstCharType, RestCharTypes...> byAnyOf(FirstCharType First,
                                                                  RestCharTypes... Rest) noexcept {
    return VariadicCharSetDelimiter<FirstCharType, RestCharTypes...>{{First, Rest...}};
}

/**
 * @brief 构造 Unicode 空白分隔符
 * @tparam CharType 底层字符类型(与切分视图一致; 默认 char)
 */
template<typename CharType = char>
WhitespaceDelimiter<CharType> byWhitespace() noexcept {
    return WhitespaceDelimiter<CharType>{&unicode::isWhitespace};
}

/**
 * @brief 构造码点谓词分隔符
 * @tparam CharType 底层字符类型(默认 char; 非 char 视图请显式指定)
 * @param Pred 码点谓词(char32_t -> bool, 须 const 可调用)
 */
template<typename CharType = char, std::predicate<char32_t> PredicateType>
PredicateDelimiter<CharType, PredicateType> byPredicate(PredicateType Pred) {
    return PredicateDelimiter<CharType, PredicateType>{std::move(Pred)};
}

/**
 * @brief 惰性分割视图(零分配; 通用 Delimiter 驱动)
 * @tparam CharType 底层字符类型
 * @tparam DelimiterType 分隔符类型(满足 Delimiter 契约)
 * @note 视图可复制; FromRight 且 MaxSplit>=0 时迭代器内部缓冲(rsplit 天然需要);
 *       含视图成员的分隔符(bySubstring/byAnyOf 视图形态)不拥有数据,
 *       调用者保证其生命周期覆盖遍历
 */
template<typename CharType, Delimiter<CharType> DelimiterType>
class SplitByView {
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
              Remaining(),
              CurrentSegment(),
              StepCount(0),
              SplitCount(0),
              Buffered(),
              BufferedMode(false),
              Exhausted(false),
              Finished(true) {
        }

        BasicStringView<CharType> operator*() const noexcept {
            return CurrentSegment;
        }

        Iterator &operator++() {
            if (Finished) {
                return *this;
            }
            if (BufferedMode) {
                ++StepCount;
                if (StepCount <= Buffered.size()) {
                    // 末段保持 Finished=false, 下一次推进才置位(保证末段可被解引用)
                    CurrentSegment = Buffered[StepCount - 1];
                }
                else {
                    Finished = true;
                }
                return *this;
            }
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
            return L.Finished || (L.Owner == R.Owner && L.StepCount == R.StepCount);
        }

        friend bool operator!=(const Iterator &L, const Iterator &R) noexcept {
            return !(L == R);
        }

    private:
        friend class SplitByView;

        // 流式模式: 推进到下一个"将被发射"的段(KeepEmpty=false 时跳过空段);
        // 末段发射后保持 Finished=false, 下一次推进才置位(保证末段可被解引用)
        void computeNext() {
            if (Finished) {
                return;
            }
            const SplitOptions Options = Owner->Options;
            for (;;) {
                if (Exhausted) {
                    Finished = true;
                    return;
                }
                const std::optional<SplitMatch> Match = Owner->Delim.find(Remaining);
                const bool ShouldSplit = Match.has_value() &&
                                         (Options.MaxSplit < 0 || SplitCount < Options.MaxSplit);
                if (!ShouldSplit) {
                    CurrentSegment = Remaining;
                    Remaining      = BasicStringView<CharType>();
                    Exhausted      = true;
                }
                else {
                    CurrentSegment = Remaining.subview(0, Match->Offset);
                    Remaining      = Remaining.subview(Match->Offset + Match->Width);
                    ++SplitCount;
                }
                if (Options.KeepEmpty || !CurrentSegment.isEmpty()) {
                    ++StepCount;
                    return;
                }
                // 空段被跳过 → 继续
            }
        }

        const SplitByView *Owner;
        BasicStringView<CharType> Remaining;
        BasicStringView<CharType> CurrentSegment;
        size_t StepCount;
        int32_t SplitCount;
        std::vector<BasicStringView<CharType>> Buffered;
        bool BufferedMode;
        bool Exhausted;
        bool Finished;
    };

    using iterator = Iterator;

    /**
     * @param InSource 被分割内容(不拥有)
     * @param InDelim 分隔符(按值存储; 含视图成员时生命周期须覆盖遍历)
     * @param InOptions 切分选项
     */
    SplitByView(BasicStringView<CharType> InSource, DelimiterType InDelim, SplitOptions InOptions)
        : Source(InSource),
          Delim(std::move(InDelim)),
          Options(InOptions) {
    }

    iterator begin() const {
        Iterator It;
        It.Owner = this;
        if (Options.FromRight && Options.MaxSplit >= 0) {
            impl::splitForEachFromRight(Source, Delim,
                                        [&It](BasicStringView<CharType> Segment) {
                                            It.Buffered.push_back(Segment);
                                        },
                                        Options);
            It.BufferedMode = true;
            if (!It.Buffered.empty()) {
                It.CurrentSegment = It.Buffered[0];
                It.StepCount      = 1;
                It.Finished       = false;
            }
            return It;
        }
        It.Remaining = Source;
        It.Finished  = false;
        It.computeNext();
        return It;
    }

    iterator end() const noexcept {
        return Iterator();
    }

private:
    BasicStringView<CharType> Source;
    DelimiterType Delim;
    SplitOptions Options;
};

/**
 * @brief 惰性分割视图工厂(零分配; 通用 Delimiter)
 */
template<typename CharType, Delimiter<CharType> DelimiterType>
SplitByView<CharType, DelimiterType> splitView(BasicStringView<CharType> View,
                                               DelimiterType Delim,
                                               SplitOptions Options = {}) {
    return SplitByView<CharType, DelimiterType>(View, std::move(Delim), Options);
}

/**
 * @brief 惰性分割视图工厂(零分配; 单字符语法糖)
 */
template<typename CharType>
auto splitView(BasicStringView<CharType> View, CharType Separator,
               bool KeepEmpty = true, int32_t MaxSplit = -1) {
    return splitView(View, SingleCharDelimiter<CharType>{Separator},
                     SplitOptions{KeepEmpty, MaxSplit, false});
}

/**
 * @brief 惰性分割视图工厂(零分配; 子串语法糖)
 */
template<typename CharType>
auto splitView(BasicStringView<CharType> View, BasicStringView<CharType> Separator,
               bool KeepEmpty = true, int32_t MaxSplit = -1) {
    return splitView(View, bySubstring(Separator), SplitOptions{KeepEmpty, MaxSplit, false});
}

/**
 * @brief 立即分割并写入输出迭代器(零分配; 通用 Delimiter)
 * @param Out 输出迭代器(*Out++ = BasicStringView<CharType>)
 * @return 推进后的输出迭代器
 */
template<typename CharType, Delimiter<CharType> DelimiterType,
         std::output_iterator<BasicStringView<CharType>> OutputIteratorType>
OutputIteratorType splitInto(BasicStringView<CharType> View, const DelimiterType &Delim,
                             OutputIteratorType Out, SplitOptions Options = {}) {
    impl::splitForEach(View, Delim, [&Out](BasicStringView<CharType> Segment) {
        *Out++ = Segment;
    }, Options);
    return Out;
}

/**
 * @brief 立即分割并写入输出迭代器(零分配; 子串语法糖)
 */
template<typename CharType, std::output_iterator<BasicStringView<CharType>> OutputIteratorType>
OutputIteratorType splitInto(BasicStringView<CharType> View,
                             BasicStringView<CharType> Separator,
                             OutputIteratorType Out,
                             bool KeepEmpty = true,
                             int32_t MaxSplit = -1) {
    return splitInto(View, bySubstring(Separator), Out, SplitOptions{KeepEmpty, MaxSplit, false});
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
//   分隔符选择: 裸 CharType(单字符) / 裸 BasicStringView(子串) /
//   byChar / bySubstring / byAnyOf / byWhitespace / byPredicate

/**
 * @brief 立即分割(物化视图列表, 一次 vector 分配, 元素零拷贝; 通用 Delimiter)
 * @param View 被分割内容
 * @param Delim 分隔符(见 bySubstring/byAnyOf/byWhitespace/byPredicate)
 * @param Options 切分选项(KeepEmpty/MaxSplit/FromRight)
 * @return 段视图列表; 视图指向 View, 生命周期随 View
 */
template<typename CharType, Delimiter<CharType> DelimiterType>
std::vector<BasicStringView<CharType>> split(BasicStringView<CharType> View,
                                             const DelimiterType &Delim,
                                             SplitOptions Options = {}) {
    size_t Count = 0;
    impl::splitForEach(View, Delim, [&Count](BasicStringView<CharType>) { ++Count; }, Options);
    std::vector<BasicStringView<CharType>> Result;
    Result.reserve(Count);
    impl::splitForEach(View, Delim, [&Result](BasicStringView<CharType> Segment) {
        Result.push_back(Segment);
    }, Options);
    return Result;
}

/** @brief 单字符分隔符的立即分割(语义同通用版) */
template<typename CharType>
std::vector<BasicStringView<CharType>> split(BasicStringView<CharType> View,
                                             CharType Separator,
                                             bool KeepEmpty = true,
                                             int32_t MaxSplit = -1) {
    return split(View, SingleCharDelimiter<CharType>{Separator},
                 SplitOptions{KeepEmpty, MaxSplit, false});
}

/** @brief 子串分隔符的立即分割(语义同通用版) */
template<typename CharType>
std::vector<BasicStringView<CharType>> split(BasicStringView<CharType> View,
                                             BasicStringView<CharType> Separator,
                                             bool KeepEmpty = true,
                                             int32_t MaxSplit = -1) {
    return split(View, bySubstring(Separator), SplitOptions{KeepEmpty, MaxSplit, false});
}

/**
 * @brief 多字符分隔符的从右分割(Python rsplit 语义: MaxSplit 从右计, 结果仍从左到右排列)
 * @param View 被分割内容
 * @param Separator 分隔符
 * @param KeepEmpty 是否保留空段(默认 true)
 * @param MaxSplit 最大分割次数(从右计); <0 表示不限(等价 split)
 * @return 段视图列表
 */
template<typename CharType>
std::vector<BasicStringView<CharType>> rsplit(BasicStringView<CharType> View,
                                              BasicStringView<CharType> Separator,
                                              bool KeepEmpty = true,
                                              int32_t MaxSplit = -1) {
    return split(View, bySubstring(Separator), SplitOptions{KeepEmpty, MaxSplit, true});
}

/** @brief 单字符分隔符的从右分割(语义同多字符版) */
template<typename CharType>
std::vector<BasicStringView<CharType>> rsplit(BasicStringView<CharType> View,
                                              CharType Separator,
                                              bool KeepEmpty = true,
                                              int32_t MaxSplit = -1) {
    return split(View, SingleCharDelimiter<CharType>{Separator},
                 SplitOptions{KeepEmpty, MaxSplit, true});
}

/**
 * @brief 按空白连续段分割(Python str.split() 无参数语义: 空白为 Unicode 空白集,
 *        空段永不产生; 前导/尾随空白被吸收)
 * @param View 被分割内容
 * @param MaxSplit 最大分割次数(从左计); <0 表示不限
 * @return 段视图列表
 * @note MaxSplit 用尽后, 剩余原文(含内部空白)整体并入末段, 与 Python 一致;
 *       等价 split(View, byWhitespace<CharType>(), {KeepEmpty=false, MaxSplit})
 */
template<typename CharType>
std::vector<BasicStringView<CharType>> splitWhitespace(BasicStringView<CharType> View,
                                                       int32_t MaxSplit = -1) {
    return split(View, byWhitespace<CharType>(), SplitOptions{false, MaxSplit, false});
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
    for (const auto &Line : Parts) {
        ++Count;
    }
    std::vector<BasicStringView<CharType>> Result;
    Result.reserve(Count);
    for (const auto &Line : Parts) {
        Result.push_back(Line);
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
    for (const auto &Item : Parts) {
        if (!First) {
            for (const CharType C : Separator) {
                *Out++ = C;
            }
        }
        const BasicStringView<CharType> Part = Item;
        for (const CharType C : Part) {
            *Out++ = C;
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
    for (const auto &Item : Parts) {
        Total += BasicStringView<CharType>(Item).size();
        ++Count;
    }
    if (Count > 0) {
        Total += Separator.size() * (Count - 1);
    }
    BasicString<CharType> Result;
    Result.reserve(Total);
    bool First = true;
    for (const auto &Item : Parts) {
        if (!First) {
            Result.append(Separator);
        }
        Result.append(BasicStringView<CharType>(Item));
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
        throwInvalidArgumentException("string::replace: From 不能为空");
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
    const std::size_t CodePoints = impl::codePointCountOf(View);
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
    const std::size_t CodePoints = impl::codePointCountOf(View);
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
    const std::size_t CodePoints = impl::codePointCountOf(View);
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
    for (const char32_t CodePoint : View.chars()) {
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
    const std::size_t CodePoints = impl::codePointCountOf(View);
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
    for (CharType &C : std::span<CharType>(Result.data(), Result.size())) {
        const auto Unit = static_cast<char32_t>(static_cast<std::make_unsigned_t<CharType>>(C));
        if (Unit >= 'A' && Unit <= 'Z') {
            C = static_cast<CharType>(Unit + 32);
        }
    }
    return Result;
}

/** @brief 转大写(仅 ASCII 折叠, 其余码点原样保留) */
template<typename CharType>
inline BasicString<CharType> toUpperAscii(BasicStringView<CharType> View) {
    BasicString<CharType> Result(View);
    for (CharType &C : std::span<CharType>(Result.data(), Result.size())) {
        const auto Unit = static_cast<char32_t>(static_cast<std::make_unsigned_t<CharType>>(C));
        if (Unit >= 'a' && Unit <= 'z') {
            C = static_cast<CharType>(Unit - 32);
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
    for (const auto &[AUnit, BUnit] : std::views::zip(L, R)) {
        const char32_t A = impl::foldAsciiUnit(
            static_cast<char32_t>(static_cast<std::make_unsigned_t<CharType>>(AUnit)));
        const char32_t B = impl::foldAsciiUnit(
            static_cast<char32_t>(static_cast<std::make_unsigned_t<CharType>>(BUnit)));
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
    // std::views::zip 迭代到较短一侧结束(等价于原 min(L.size, R.size) 上界)
    for (const auto &[AUnit, BUnit] : std::views::zip(L, R)) {
        const char32_t A = impl::foldAsciiUnit(
            static_cast<char32_t>(static_cast<std::make_unsigned_t<CharType>>(AUnit)));
        const char32_t B = impl::foldAsciiUnit(
            static_cast<char32_t>(static_cast<std::make_unsigned_t<CharType>>(BUnit)));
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
