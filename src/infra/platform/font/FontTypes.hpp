// FontTypes.hpp — 系统字体词汇表: 字体描述 / 匹配请求 / 匹配结果.
//
// 本头文件只定义"系统字体发现"的数据词汇, 与任何平台头无关 —— 平台相关
// 事实(字体数据库模型差异: DirectWrite 家族分组 / CoreText cascade /
// fontconfig 规则)一律由各字体后端翻译成这里的中性表示.
//
// 语义约定:
//   * Weight 采用 CSS 数值字重(100 Thin ... 400 Regular ... 900 Black),
//     各后端负责从本地表示换算(CoreText 归一化 -1..1 / DirectWrite 100-950);
//   * SourcePath 为字体文件路径(UTF-8, POSIX/Windows 各自平台风格),
//     供引擎字体库(FreeType)直接打开; 系统字体文件不可随包分发, 引擎只
//     持有路径;
//   * Language 为 BCP-47 语言标签("zh-Hans" / "en"), 用于回退链查询.

#pragma once

#include <cstdint>
#include <string>

namespace infra {

/**
 * @brief 系统字体描述(枚举输出 / 匹配结果的载荷).
 * @note 一个 family 可对应多个条目(每字重/样式一条), 也可多个条目共用一个
 *       文件(如 .ttc 集合); 聚合语义已由后端归一化.
 */
struct FontDescriptor {
    std::string FamilyName;      ///< 家族名(UTF-8)
    std::string StyleName;       ///< 样式名(Regular/Bold/Italic..., UTF-8, 可空)
    uint16_t    Weight{400};     ///< CSS 数值字重(100-900), 0 = 未提供
    bool        Italic{false};
    bool        Monospace{false};
    bool        VariableFont{false};  ///< 是否可变字体(含设计轴)
    std::string SourcePath;      ///< 字体文件路径(可空: 无文件型/无法定位)
};

/**
 * @brief 字体匹配请求.
 */
struct FontMatchRequest {
    std::string FamilyName;      ///< 期望家族名(UTF-8; 空 = 只按回退链)
    uint16_t    Weight{400};     ///< 期望字重(0 = 不关心)
    bool        Italic{false};
    std::string Language;        ///< BCP-47 语言标签(用于回退; 空 = 系统默认)
};

/**
 * @brief 字体匹配结果.
 * @note 匹配失败时 FamilyName 为空; IsFallback 标记结果来自系统回退而非
 *       精确匹配(引擎据此决定是否继续在字体库内查找随包字体).
 */
struct FontMatchResult {
    FontDescriptor Font;
    bool           IsFallback{false};
};

} // namespace infra
