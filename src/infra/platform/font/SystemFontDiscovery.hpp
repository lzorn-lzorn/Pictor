// SystemFontDiscovery.hpp — 系统字体路径发现: 枚举 + FreeType 覆盖度打分.
//
// __ui SystemFonts 的收编(经用户指示下移平台层): 系统字体枚举经
// IFontProvider 归一为带文件路径的 FontDescriptor(CoreText 枚举描述符
// 带 URL; 级联表 fallbackChain 的描述符不带路径, 不可直接当字体文件用),
// 再以 FreeType 逐路径探测字形覆盖(拉丁 A / 中文 CJK / 欧元符号),
// 打分排序选出少量默认文本字体路径; 彩色(emoji)字体另列.
//
// 用途: 引擎文字子系统初始化 caelum FontService 的默认字体与回退链.
// 无字体能力平台(Null 提供者)返回空集 —— 调用方降级"仅随包字体".
// 线程契约: 冷路径(初始化一次), 主线程.

#pragma once

#include <infra/platform/font/IFontProvider.hpp>

#include <string>
#include <vector>

namespace infra::platform {

/**
 * @brief 发现出的系统字体路径集合(按覆盖度降序).
 */
struct SystemFontSet
{
    std::vector<std::string> TextFontPaths;   ///< 文本字体(拉丁+CJK 覆盖), 至多 4 条
    std::vector<std::string> EmojiFontPaths;  ///< 彩色字形字体, 至多 2 条
};

/**
 * @brief 枚举系统字体并按其字形覆盖度选出默认字体路径.
 * @param Provider 字体发现提供者(CoreText/Null; 枚举结果须含文件路径)
 * @return 文本字体路径(首项 = 拉丁+CJK 全覆盖, 推荐作默认字体)+ emoji
 *         路径(推荐作回退); 枚举失败/无字体能力时为空.
 * @note 打分规则与 __ui SystemFonts 一致: 覆盖 {中, 你, 氼, €} 各 1 分,
 *       非粗体非斜体 +1 分; 仅可缩放且含 'A' 字形的字体参与.
 */
[[nodiscard]] SystemFontSet discoverSystemFontPaths(IFontProvider& Provider);

} // namespace infra::platform
