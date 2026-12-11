#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
generate_tables.py — 生成 Unicode 重表(unicode_data)的 C++ 源文件。

数据源: Unicode 15.1.0 UCD
  - UnicodeData.txt          类别/组合类/分解/简单大小写映射
  - CaseFolding.txt          C+F 完整折叠(多码点展开)
  - SpecialCasing.txt        上下文相关大小写(希腊末位 sigma / 立陶宛规则)
  - DerivedCoreProperties.txt XID_Start / XID_Continue
  - PropList.txt             Other_Uppercase / Other_Lowercase(15.1 起自 DerivedCore 移入)
  - CompositionExclusions.txt NFC 重组排除集

输出(勿手改, 需要更新时重跑本脚本):
  - UnicodeData.hpp         访问器声明(infra::unicode::unicode_data)
  - UnicodeDataTables.cpp   全部表数据(单 TU 冷数据, 链接期可裁剪)

用法: python generate_tables.py <ucd 目录> <输出目录>
"""

import sys
import os


# ---------------------------------------------------------------------------
# 解析 UCD
# ---------------------------------------------------------------------------

def parse_unicodedata(path):
    """cp -> {cat, ccc, canonical, compatible, upper, lower, title}

    unicode.org 提供的 UnicodeData.txt 对大区间(如 CJK 表意文字)使用
    "<名字, First>" / "<名字, Last>" 缩写, 解析时展开为逐个码点。
    """
    entries = {}
    open_ranges = {}  # 名字 -> 起始码点
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line:
                continue
            fields = line.split(";")
            cp = int(fields[0], 16)
            name = fields[1]
            if name.endswith(", First>"):
                open_ranges[name[:-len(", First>")] + ">"] = cp
                continue
            if name.endswith(", Last>"):
                key = name[:-len(", Last>")] + ">"
                if key in open_ranges:
                    first = open_ranges.pop(key)
                    entry = {
                        "cat": fields[2],
                        "ccc": int(fields[3] or "0"),
                        "canonical": None,
                        "compatible": None,
                        "upper": int(fields[12], 16) if fields[12] else 0,
                        "lower": int(fields[13], 16) if fields[13] else 0,
                        "title": int(fields[14], 16) if fields[14] else 0,
                    }
                    for expanded in range(first, cp + 1):
                        entries[expanded] = entry
                    continue
            decomp = fields[5]
            canonical = None
            compatible = None
            if decomp:
                parts = decomp.split()
                if parts[0].startswith("<"):
                    compatible = [int(x, 16) for x in parts[1:]]
                else:
                    canonical = [int(x, 16) for x in parts]
            entries[cp] = {
                "cat": fields[2],
                "ccc": int(fields[3] or "0"),
                "canonical": canonical,
                "compatible": compatible,
                "upper": int(fields[12], 16) if fields[12] else 0,
                "lower": int(fields[13], 16) if fields[13] else 0,
                "title": int(fields[14], 16) if fields[14] else 0,
            }
    return entries


def parse_casefold(path):
    """cp -> [映射码点](C 与 F 状态取并集, F 优先)"""
    folds = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [x.strip() for x in line.split(";")]
            cp = int(fields[0], 16)
            status = fields[1]
            mapping = [int(x, 16) for x in fields[2].split()]
            if status in ("C", "F"):
                folds[cp] = mapping
    return folds


SPECIAL_CONDITIONS = {
    "Final_Sigma": "FinalSigma",
    "After_Soft_Dotted": "AfterSoftDotted",
    "More_Above": "MoreAbove",
    "Not_Before_Dot": "NotBeforeDot",
}


def parse_special(path):
    """返回特殊大小写项: {cp, lower[], title[], upper[], condition 或 None}。
    仅语言的无条件项(如 "tr")属区域规则, 默认区域不采用 → 跳过。
    """
    entries = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].rstrip()
            if not line.strip():
                continue
            fields = [x.strip() for x in line.split(";")]
            cp = int(fields[0], 16)
            lower = [int(x, 16) for x in fields[1].split()] if fields[1] else []
            title = [int(x, 16) for x in fields[2].split()] if fields[2] else []
            upper = [int(x, 16) for x in fields[3].split()] if fields[3] else []
            tail = fields[4]
            condition = None
            if tail:
                tokens = tail.split()
                last = tokens[-1]
                if last in SPECIAL_CONDITIONS:
                    condition = last
                else:
                    continue  # 区域专用无条件规则, 默认区域跳过
            entries.append({
                "cp": cp,
                "lower": lower,
                "title": title,
                "upper": upper,
                "condition": condition,
            })
    return entries


def parse_derived(path):
    """property -> set(cp)"""
    props = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [x.strip() for x in line.split(";")]
            if len(fields) < 2:
                continue
            codes = fields[0]
            prop = fields[1]
            value = props.setdefault(prop, set())
            if ".." in codes:
                a, b = codes.split("..")
                lo, hi = int(a, 16), int(b, 16)
                for cp in range(lo, hi + 1):
                    value.add(cp)
            else:
                value.add(int(codes, 16))
    return props


def parse_exclusions(path):
    result = set()
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            codes = line.split(";")[0].strip()
            if not codes:
                continue
            if ".." in codes:
                a, b = codes.split("..")
                lo, hi = int(a, 16), int(b, 16)
                for cp in range(lo, hi + 1):
                    result.add(cp)
            else:
                result.add(int(codes, 16))
    return result


def ranges_of(cps):
    """升序码点集合 → 连续区间列表 [(first, last)]"""
    result = []
    start = prev = None
    for cp in sorted(cps):
        if start is None:
            start = prev = cp
        elif cp == prev + 1:
            prev = cp
        else:
            result.append((start, prev))
            start = prev = cp
    if start is not None:
        result.append((start, prev))
    return result


# ---------------------------------------------------------------------------
# C++ 生成
# ---------------------------------------------------------------------------

HPP_TEMPLATE = """//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_UNICODEDATA_HPP
#define PICTOR_INFRA_UNICODEDATA_HPP

/**
 * @file UnicodeData.hpp
 * @brief Unicode 重表访问器(infra::unicode::unicode_data)——生成文件, 勿手改。
 *
 * 数据源: Unicode {version} UCD(UnicodeData.txt / CaseFolding.txt /
 * SpecialCasing.txt / DerivedCoreProperties.txt / CompositionExclusions.txt),
 * 由 unicode_tables/generate_tables.py 生成。表数据位于 UnicodeDataTables.cpp
 * (单 TU 冷数据, 经 InfraStringUnicode 静态库编译一次, 链接期可裁剪)。
 * 查找均为二分/线性搜索, 无分配, 实时路径可用。
 */

#include <cstddef>
#include <cstdint>

namespace infra {{
namespace unicode {{
namespace unicode_data {{

/** @brief 数据所基于的 Unicode 版本 */
constexpr char UnicodeVersion[] = "{version}";

struct UcdRange {{
    std::uint32_t First;
    std::uint32_t Last;
}};

enum class EGeneralCategory : std::uint8_t {{
    Unassigned, Lu, Ll, Lt, Lm, Lo, Mn, Mc, Me, Nd, Nl, No, Zs, Zl, Zp, Cc, Cf, Cs, Co,
    Pc, Pd, Ps, Pe, Pi, Pf, Po, Sm, Sc, Sk, So
}};

enum class ESpecialCondition : std::uint8_t {{
    None, FinalSigma, AfterSoftDotted, MoreAbove, NotBeforeDot
}};

struct SpecialCaseEntry {{
    std::uint32_t CodePoint;
    char32_t Lower[3];
    char32_t Title[3];
    char32_t Upper[3];
    std::uint8_t LowerCount;
    std::uint8_t TitleCount;
    std::uint8_t UpperCount;
    ESpecialCondition Condition;
}};

EGeneralCategory generalCategoryOf(char32_t CodePoint) noexcept;
std::uint8_t combiningClassOf(char32_t CodePoint) noexcept;
char32_t simpleUpperCaseOf(char32_t CodePoint) noexcept;
char32_t simpleLowerCaseOf(char32_t CodePoint) noexcept;
char32_t simpleTitleCaseOf(char32_t CodePoint) noexcept;
const char32_t *decompositionOf(char32_t CodePoint, std::uint32_t *OutCount,
                                bool *OutCompatibility) noexcept;
const char32_t *caseFoldOf(char32_t CodePoint, std::uint32_t *OutCount) noexcept;
char32_t composePair(char32_t First, char32_t Second) noexcept;
bool isXidStart(char32_t CodePoint) noexcept;
bool isXidContinue(char32_t CodePoint) noexcept;
bool isOtherUppercase(char32_t CodePoint) noexcept;
bool isOtherLowercase(char32_t CodePoint) noexcept;
bool isAssigned(char32_t CodePoint) noexcept;
const SpecialCaseEntry *specialCaseEntries() noexcept;
std::size_t specialCaseEntryCount() noexcept;

}} // namespace unicode_data
}} // namespace unicode
}} // namespace infra

#endif //PICTOR_INFRA_UNICODEDATA_HPP
"""

CPP_HEADER = """//
// Created by Administrator on 2026/11/29.
//

/**
 * @file UnicodeDataTables.cpp
 * @brief Unicode 重表数据——生成文件, 勿手改(由 unicode_tables/generate_tables.py 生成)。
 *
 * 全部数据集中在单一翻译单元(冷数据), 经 InfraStringUnicode 静态库编译一次;
 * 需要裁剪二进制体积的使用方可选择不链接该库(此时不可使用
 * Classify/CaseMap/Normalize 的重表路径)。
 */

#include <infra/string/impl/tables/unicode_tables/UnicodeData.hpp>

namespace infra {
namespace unicode {
namespace unicode_data {
namespace {

// ---------------------------------------------------------------------------
// 通用查找
// ---------------------------------------------------------------------------

template <std::size_t N>
bool inRanges(const UcdRange (&Ranges)[N], char32_t CodePoint) noexcept {
    std::size_t Low = 0;
    std::size_t High = N;
    while (Low < High) {
        const std::size_t Mid = Low + (High - Low) / 2;
        if (CodePoint < Ranges[Mid].First) {
            High = Mid;
        } else if (CodePoint > Ranges[Mid].Last) {
            Low = Mid + 1;
        } else {
            return true;
        }
    }
    return false;
}

"""


def emit_ranges(name, ranges):
    lines = ["constexpr UcdRange %s[] = {" % name]
    if not ranges:
        # 空表: 域外哨兵(合法码点永不命中), 避免零长数组
        lines.append("    { 0x110000, 0x110000 }")
    else:
        for i, (first, last) in enumerate(ranges):
            sep = "," if i != len(ranges) - 1 else ""
            lines.append("    { 0x%04X, 0x%04X }%s" % (first, last, sep))
    lines.append("};")
    return "\n".join(lines)


def emit_map(name, mapping):
    items = sorted(mapping.items())
    lines = ["struct %sEntry { std::uint32_t CodePoint; std::uint32_t Mapped; };" % name]
    lines.append("constexpr %sEntry %s[] = {" % (name, name))
    for i, (cp, mapped) in enumerate(items):
        sep = "," if i != len(items) - 1 else ""
        lines.append("    { 0x%04X, 0x%04X }%s" % (cp, mapped, sep))
    lines.append("};")
    return "\n".join(lines)


def emit_sequences(name, mapping):
    """变长码点序列映射(如完整折叠 ß → ss): 条目 + 池"""
    items = sorted(mapping.items())
    pool = []
    lines = ["struct %sEntry { std::uint32_t CodePoint; std::uint32_t Count; std::uint32_t Offset; };" % name]
    lines.append("constexpr %sEntry %s[] = {" % (name, name))
    for i, (cp, seq) in enumerate(items):
        offset = len(pool)
        pool.extend(seq)
        sep = "," if i != len(items) - 1 else ""
        lines.append("    { 0x%04X, %d, %d }%s" % (cp, len(seq), offset, sep))
    lines.append("};")
    lines.append("constexpr std::uint32_t %sPool[] = {" % name)
    for i, cp in enumerate(pool):
        sep = "," if i != len(pool) - 1 else ""
        lines.append("    0x%04X%s" % (cp, sep))
    lines.append("};")
    return "\n".join(lines)


def emit_decomp(decomp_entries, decomp_pool):
    lines = [
        "struct DecompEntry { std::uint32_t CodePoint; std::uint32_t Count;"
        " std::uint32_t Offset; std::uint32_t Compatible; };"
    ]
    entries = sorted(decomp_entries, key=lambda e: e[0])
    lines.append("constexpr DecompEntry DecompEntries[] = {")
    for i, (cp, count, offset, compat) in enumerate(entries):
        sep = "," if i != len(entries) - 1 else ""
        lines.append("    { 0x%04X, %d, %d, %d }%s" % (cp, count, offset, 1 if compat else 0, sep))
    lines.append("};")
    lines.append("constexpr std::uint32_t DecompPool[] = {")
    pool = list(decomp_pool)
    for i, cp in enumerate(pool):
        sep = "," if i != len(pool) - 1 else ""
        lines.append("    0x%04X%s" % (cp, sep))
    lines.append("};")
    return "\n".join(lines)


def emit_compose(pairs):
    lines = [
        "struct ComposeEntry { std::uint32_t First; std::uint32_t Second;"
        " std::uint32_t Composed; };"
    ]
    items = sorted(pairs, key=lambda p: (p[0], p[1]))
    lines.append("constexpr ComposeEntry ComposeEntries[] = {")
    for i, (a, b, c) in enumerate(items):
        sep = "," if i != len(items) - 1 else ""
        lines.append("    { 0x%04X, 0x%04X, 0x%04X }%s" % (a, b, c, sep))
    lines.append("};")
    return "\n".join(lines)


def emit_special(entries):
    lines = ["constexpr SpecialCaseEntry SpecialCaseEntries[] = {"]
    items = sorted(entries, key=lambda e: (e["cp"], (e["condition"] or "")))
    for i, e in enumerate(items):
        sep = "," if i != len(items) - 1 else ""
        lower = ", ".join("0x%04X" % x for x in e["lower"])
        title = ", ".join("0x%04X" % x for x in e["title"])
        upper = ", ".join("0x%04X" % x for x in e["upper"])
        cond = "None" if e["condition"] is None else SPECIAL_CONDITIONS[e["condition"]]
        lines.append(
            "    { 0x%04X, { %s }, { %s }, { %s }, %d, %d, %d, ESpecialCondition::%s }%s"
            % (e["cp"], lower, title, upper, len(e["lower"]), len(e["title"]),
               len(e["upper"]), cond, sep))
    lines.append("};")
    return "\n".join(lines)


def build_footer(categories, ccc_values, decomp_count):
    cat_lines = ["EGeneralCategory generalCategoryOf(char32_t CodePoint) noexcept {"]
    for name in ["Lu", "Ll", "Lt", "Lm", "Lo", "Mn", "Mc", "Me", "Nd", "Nl", "No",
                 "Zs", "Zl", "Zp", "Cc", "Cf", "Cs", "Co", "Pc", "Pd", "Ps", "Pe",
                 "Pi", "Pf", "Po", "Sm", "Sc", "Sk", "So"]:
        if name in categories:
            cat_lines.append(
                "    if (inRanges(Category%sRanges, CodePoint)) return EGeneralCategory::%s;" % (name, name))
    cat_lines.append("    return EGeneralCategory::Unassigned;")
    cat_lines.append("}")

    ccc_lines = ["std::uint8_t combiningClassOf(char32_t CodePoint) noexcept {"]
    for n in ccc_values:
        ccc_lines.append("    if (inRanges(Ccc%dRanges, CodePoint)) return static_cast<std::uint8_t>(%d);" % (n, n))
    ccc_lines.append("    return 0;")
    ccc_lines.append("}")

    footer = """
} // namespace

// ---------------------------------------------------------------------------
// 访问器实现(二分/线性查找)
// ---------------------------------------------------------------------------

""" + "\n".join(cat_lines) + "\n\n" + "\n".join(ccc_lines) + """

template <typename Entry, std::size_t N>
char32_t mapLookup(const Entry (&Table)[N], char32_t CodePoint) noexcept {
    std::size_t Low = 0;
    std::size_t High = N;
    while (Low < High) {
        const std::size_t Mid = Low + (High - Low) / 2;
        if (Table[Mid].CodePoint == CodePoint) {
            return static_cast<char32_t>(Table[Mid].Mapped);
        }
        if (Table[Mid].CodePoint < CodePoint) {
            Low = Mid + 1;
        } else {
            High = Mid;
        }
    }
    return 0;
}

char32_t simpleUpperCaseOf(char32_t CodePoint) noexcept {
    return mapLookup(SimpleUpper, CodePoint);
}

char32_t simpleLowerCaseOf(char32_t CodePoint) noexcept {
    return mapLookup(SimpleLower, CodePoint);
}

char32_t simpleTitleCaseOf(char32_t CodePoint) noexcept {
    return mapLookup(SimpleTitle, CodePoint);
}

const char32_t *decompositionOf(char32_t CodePoint, std::uint32_t *OutCount,
                                bool *OutCompatibility) noexcept {
    std::size_t Low = 0;
    std::size_t High = sizeof(DecompEntries) / sizeof(DecompEntries[0]);
    while (Low < High) {
        const std::size_t Mid = Low + (High - Low) / 2;
        if (DecompEntries[Mid].CodePoint == CodePoint) {
            if (OutCount) {
                *OutCount = DecompEntries[Mid].Count;
            }
            if (OutCompatibility) {
                *OutCompatibility = DecompEntries[Mid].Compatible != 0;
            }
            return reinterpret_cast<const char32_t *>(DecompPool + DecompEntries[Mid].Offset);
        }
        if (DecompEntries[Mid].CodePoint < CodePoint) {
            Low = Mid + 1;
        } else {
            High = Mid;
        }
    }
    if (OutCount) {
        *OutCount = 0;
    }
    if (OutCompatibility) {
        *OutCompatibility = false;
    }
    return nullptr;
}

const char32_t *caseFoldOf(char32_t CodePoint, std::uint32_t *OutCount) noexcept {
    std::size_t Low = 0;
    std::size_t High = sizeof(CaseFold) / sizeof(CaseFold[0]);
    while (Low < High) {
        const std::size_t Mid = Low + (High - Low) / 2;
        if (CaseFold[Mid].CodePoint == CodePoint) {
            if (OutCount) {
                *OutCount = CaseFold[Mid].Count;
            }
            return reinterpret_cast<const char32_t *>(CaseFoldPool + CaseFold[Mid].Offset);
        }
        if (CaseFold[Mid].CodePoint < CodePoint) {
            Low = Mid + 1;
        } else {
            High = Mid;
        }
    }
    if (OutCount) {
        *OutCount = 0;
    }
    return nullptr;
}

char32_t composePair(char32_t First, char32_t Second) noexcept {
    std::size_t Low = 0;
    std::size_t High = sizeof(ComposeEntries) / sizeof(ComposeEntries[0]);
    while (Low < High) {
        const std::size_t Mid = Low + (High - Low) / 2;
        if (ComposeEntries[Mid].First == First && ComposeEntries[Mid].Second == Second) {
            return static_cast<char32_t>(ComposeEntries[Mid].Composed);
        }
        if (ComposeEntries[Mid].First < First ||
            (ComposeEntries[Mid].First == First && ComposeEntries[Mid].Second < Second)) {
            Low = Mid + 1;
        } else {
            High = Mid;
        }
    }
    return 0;
}

bool isXidStart(char32_t CodePoint) noexcept { return inRanges(XidStartRanges, CodePoint); }
bool isXidContinue(char32_t CodePoint) noexcept { return inRanges(XidContinueRanges, CodePoint); }
bool isOtherUppercase(char32_t CodePoint) noexcept { return inRanges(OtherUpperRanges, CodePoint); }
bool isOtherLowercase(char32_t CodePoint) noexcept { return inRanges(OtherLowerRanges, CodePoint); }
bool isAssigned(char32_t CodePoint) noexcept { return inRanges(AssignedRanges, CodePoint); }

const SpecialCaseEntry *specialCaseEntries() noexcept { return SpecialCaseEntries; }
std::size_t specialCaseEntryCount() noexcept {
    return sizeof(SpecialCaseEntries) / sizeof(SpecialCaseEntries[0]);
}

} // namespace unicode_data
} // namespace unicode
} // namespace infra
"""
    return footer


def main():
    if len(sys.argv) != 3:
        print("用法: python generate_tables.py <ucd 目录> <输出目录>")
        return 1
    ucd_dir, out_dir = sys.argv[1], sys.argv[2]
    os.makedirs(out_dir, exist_ok=True)

    # ---- 解析 ----
    data = parse_unicodedata(os.path.join(ucd_dir, "UnicodeData.txt"))
    folds = parse_casefold(os.path.join(ucd_dir, "CaseFolding.txt"))
    special = parse_special(os.path.join(ucd_dir, "SpecialCasing.txt"))
    derived = parse_derived(os.path.join(ucd_dir, "DerivedCoreProperties.txt"))
    prop_list = parse_derived(os.path.join(ucd_dir, "PropList.txt"))
    exclusions = parse_exclusions(os.path.join(ucd_dir, "CompositionExclusions.txt"))

    categories = {}
    for cp, e in data.items():
        categories.setdefault(e["cat"], set()).add(cp)

    ccc_sets = {}
    for cp, e in data.items():
        if e["ccc"] != 0:
            ccc_sets.setdefault(e["ccc"], set()).add(cp)

    simple_upper = {cp: e["upper"] for cp, e in data.items() if e["upper"]}
    simple_lower = {cp: e["lower"] for cp, e in data.items() if e["lower"]}
    simple_title = {cp: e["title"] for cp, e in data.items() if e["title"]}

    # 分解表(规范 + 兼容共用池; 码点升序)
    decomp_entries = []
    decomp_pool = []
    for cp in sorted(data):
        e = data[cp]
        for seq, compat in ((e["canonical"], False), (e["compatible"], True)):
            if seq is None:
                continue
            offset = len(decomp_pool)
            decomp_pool.extend(seq)
            decomp_entries.append((cp, len(seq), offset, compat))

    # 重组对: 规范分解长度 2 且第二项为组合标记(CCC != 0), 排除组合排除集
    compose_pairs = []
    for cp in sorted(data):
        seq = data[cp]["canonical"]
        if not seq or len(seq) != 2:
            continue
        if cp in exclusions:
            continue
        if data[seq[1]]["ccc"] == 0:
            continue  # 第二项必须是组合标记(非零 CCC)
        compose_pairs.append((seq[0], seq[1], cp))

    assigned = set(data.keys())
    xid_start = derived.get("XID_Start", set())
    xid_continue = derived.get("XID_Continue", set())
    other_upper = prop_list.get("Other_Uppercase", set())
    other_lower = prop_list.get("Other_Lowercase", set())

    # ---- 生成 ----
    cpp = [CPP_HEADER]
    cpp.append("// 类别区间(按 EGGeneralCategory 枚举序)")
    for name in ["Lu", "Ll", "Lt", "Lm", "Lo", "Mn", "Mc", "Me", "Nd", "Nl", "No",
                 "Zs", "Zl", "Zp", "Cc", "Cf", "Cs", "Co", "Pc", "Pd", "Ps", "Pe",
                 "Pi", "Pf", "Po", "Sm", "Sc", "Sk", "So"]:
        cpp.append(emit_ranges("Category%sRanges" % name, ranges_of(categories.get(name, set()))))
        cpp.append("")
    cpp.append("// 组合类(CCC)区间")
    for ccc in sorted(ccc_sets):
        cpp.append(emit_ranges("Ccc%dRanges" % ccc, ranges_of(ccc_sets[ccc])))
        cpp.append("")
    cpp.append("// 简单大小写映射")
    cpp.append(emit_map("SimpleUpper", simple_upper))
    cpp.append(emit_map("SimpleLower", simple_lower))
    cpp.append(emit_map("SimpleTitle", simple_title))
    cpp.append("")
    cpp.append("// 分解表(规范与兼容共用池)")
    cpp.append(emit_decomp(decomp_entries, decomp_pool))
    cpp.append("")
    cpp.append("// 重组对(规范组合)")
    cpp.append(emit_compose(compose_pairs))
    cpp.append("")
    cpp.append("// 折叠映射(C+F, 含多码点序列)")
    cpp.append(emit_sequences("CaseFold", folds))
    cpp.append("")
    cpp.append("// 上下文大小写(SpecialCasing)")
    cpp.append(emit_special(special))
    cpp.append("")
    cpp.append("// XID / Other 属性 / 已分配区间")
    cpp.append(emit_ranges("XidStartRanges", ranges_of(xid_start)))
    cpp.append(emit_ranges("XidContinueRanges", ranges_of(xid_continue)))
    cpp.append(emit_ranges("OtherUpperRanges", ranges_of(other_upper)))
    cpp.append(emit_ranges("OtherLowerRanges", ranges_of(other_lower)))
    cpp.append(emit_ranges("AssignedRanges", ranges_of(assigned)))
    cpp.append("")

    footer = build_footer(set(categories.keys()), sorted(ccc_sets), len(decomp_entries))
    cpp.append(footer)

    hpp = HPP_TEMPLATE.format(version="15.1.0")

    with open(os.path.join(out_dir, "UnicodeData.hpp"), "w", encoding="utf-8", newline="\n") as f:
        f.write(hpp)
    with open(os.path.join(out_dir, "UnicodeDataTables.cpp"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(cpp))
    print("OK: 类别 %d 组, CCC %d 组, 简单映射 %d/%d/%d, 分解 %d, 重组 %d, 折叠 %d, 特殊规则 %d, XID %d/%d"
          % (len(categories), len(ccc_sets), len(simple_upper), len(simple_lower),
             len(simple_title), len(decomp_entries), len(compose_pairs), len(folds),
             len(special), len(xid_start), len(xid_continue)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
