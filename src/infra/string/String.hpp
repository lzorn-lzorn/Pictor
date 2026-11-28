//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_STRING_HPP
#define PICTOR_INFRA_STRING_HPP

/**
 * @file String.hpp
 * @brief infra 字符串库统一入口: 全部对外 API 经此头文件获得。
 *
 * ── 类型速查 ────────────────────────────────────────────────────────────────
 *   拥有字符串   U8String  = BasicString<char>      (UTF-8, 引擎主串, 24 字节三态)
 *                U16String = BasicString<char16_t>  (UTF-16)
 *                U32String = BasicString<char32_t>  (UTF-32)
 *   非拥有视图   U8StringView / U16StringView / U32StringView
 *                (兼容短名 String/String16/String32, StringView/StringView16/StringView32)
 *   定长字符串   FixedString<N, CharType>(编译期容量, constexpr 友好, 零堆分配)
 *   驻留        InternedString(4B 句柄, 比较即整数比较) + InternTable(全局驻留表)
 *
 * ── 模块地图(实现均在 string/detail, 直接包含亦可用但不推荐) ─────────────────
 *   存储/视图   detail/BasicString.hpp / detail/StringView.hpp /
 *               detail/CodePointIterator.hpp(诚实迭代器分类)
 *   算法层      infra::string :: strip/lstrip/rstrip(别名 trim/trimLeft/trimRight/
 *               trimIf 谓词修剪) / removePrefix/removeSuffix(视图) /
 *               cut/cutPrefix/cutSuffix(拥有, 一次分配) /
 *               split/rsplit(立即物化视图列表) / splitWhitespace(空白连续段) /
 *               lines(按行) / splitView/splitLines(惰性) / splitInto(输出迭代器) /
 *               join/partition/removePrefix/removeSuffix/
 *               padLeft/padRight/padCenter/zfill/expandTabs/replace/
 *               toLowerAscii/toUpperAscii/equalsCaseInsensitive/compareCaseInsensitive/
 *               concatenate(一次分配拼接, 零中间临时)
 *   编码/转码   infra::unicode :: Decoder/Encoder/isValidUtf8/isWhitespace/
 *               doUTF8ToUTF16/doUTF16ToUTF8/doUTF8ToUTF32/doUTF16ToUTF32/
 *               doUTF32ToUTF8/doUTF32ToUTF16/detectEncoding(两遍式, Strict/Replace)
 *   分类(M6)    infra::unicode :: isAlpha/isDigit/isDecimal/isNumeric/isAlnum/
 *               isSpace/isUpper/isLower/isTitleCase/isCased/isPrintable/
 *               isIdentifier/isTitle(表驱动, ASCII 快路径)
 *   大小写(M6)  infra::unicode :: toUpper/toLower/toCasefold/toSwapCase/toTitle/
 *               toCapitalize(SpecialCasing 上下文规则, C+F 完整折叠)
 *   规范化(M6)  infra::unicode :: normalizeNfc/Nfd/Nfkc/Nfkd(UAX #15, Hangul 算法)
 *   哈希        infra::hash :: fnv1a64/foldCaseAscii/TransparentHash
 *               + std::hash<U8String/U8StringView/FixedString/InternedString> 特化
 *   数值        infra::parse :: parseInt/parseUInt/parseFloat/appendInt/appendFloat/
 *               toString(任意进制 2..36, 失败返回 compat::Optional 空值)
 *   驻留        InternTable :: internOrFind/find/internBulk/getViewOf/
 *               dump/load(槽号稳定序列化) + getGlobalInternTable()
 *
 * ── 使用要点 ────────────────────────────────────────────────────────────────
 *   1. 接口参数一律用视图(U8StringView), 返回优先视图; 拥有权显式物化
 *      (substr/concatenate/toString);
 *   2. 一切操作以 size 为准, 内容可含 '\0'; data()/asCStr() 恒空终止;
 *   3. 热路径特征: SSO(≤21 字节)零分配; 纯 ASCII 内容走字节级快路径,
 *      不触碰 Unicode 重表; intern 查找仅分片锁;
 *   4. Unicode 重表(分类/大小写/规范化)经 InfraStringUnicode 静态库链接,
 *      不链接该库则三个重表模块不可用, 其余全部功能不受影响;
 *   5. 字面量: "text"_sv 零成本视图, "text"_S 拥有字符串(infra::literals);
 *   6. 算法层不隐式分配; locale 永不参与; 哈希不承诺跨版本稳定(存档引用驻留名索引)。
 */

#include <cstddef>

// 实现模块(唯一对外入口; 各头文件自洽, 需要裁剪编译时间时可单独包含 detail)
#include <infra/string/detail/Allocator.hpp>
#include <infra/string/detail/Policies.hpp>
#include <infra/string/detail/Unicode.hpp>
#include <infra/string/detail/CodePointIterator.hpp>
#include <infra/string/detail/StringView.hpp>
#include <infra/string/detail/BasicString.hpp>
#include <infra/string/detail/FixedString.hpp>
#include <infra/string/detail/StringAlgo.hpp>
#include <infra/string/detail/Hashing.hpp>
#include <infra/string/detail/Transcode.hpp>
#include <infra/string/detail/InternedString.hpp>
#include <infra/string/detail/InternTable.hpp>
#include <infra/string/detail/Parse.hpp>
#include <infra/string/detail/Classify.hpp>
#include <infra/string/detail/CaseMap.hpp>
#include <infra/string/detail/Normalize.hpp>

namespace infra{

// ---------------------------------------------------------------------------
// 常用类型别名(与编码宽度一一对应; 引擎主串为 UTF-8 的 U8String)
// ---------------------------------------------------------------------------
using U8String  = BasicString<char>;
using U16String = BasicString<char16_t>;
using U32String = BasicString<char32_t>;

using U8StringView  = BasicStringView<char>;
using U16StringView = BasicStringView<char16_t>;
using U32StringView = BasicStringView<char32_t>;

// ---------------------------------------------------------------------------
// 字面量(infra::literals; 使用方自行 using 引入)
// ---------------------------------------------------------------------------
namespace literals{

/**
 * @brief 零成本视图字面量: "text"_sv → U8StringView(不分配, 编译期算长)
 * @param Text NUL 结尾字面量
 * @param Count 字面量长度(编译器注入)
 */
inline U8StringView operator""_sv(const char *Text, std::size_t Count) noexcept {
    return U8StringView(Text, Count);
}

/**
 * @brief 拥有字符串字面量: "text"_S → U8String(长度编译期已知, 一次拷贝)
 * @param Text NUL 结尾字面量
 * @param Count 字面量长度(编译器注入)
 * @note 需要拥有权的场景使用; 只读场景优先 "_sv"(零成本)
 */
inline U8String operator""_S(const char *Text, std::size_t Count) {
    return U8String(Text, Count);
}

} // namespace literals

} // namespace infra

#endif //PICTOR_INFRA_STRING_HPP
