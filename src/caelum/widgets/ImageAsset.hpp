// ImageAsset.hpp — 图片资产解析(源路径/图标名 → CPU RGBA8 Image).
//
// 约定(json "source" / 按钮 "icon" 字段共用):
//   * 图标名(无路径分隔符、无扩展名): "folder" → assets/svg/folder.svg;
//   * 相对路径: "bg/bg.png" → assets/bg/bg.png;
//   * 搜索候选: 相对运行目录的 ["", "../", "../../", "../../../"] ×
//     "assets/" 前缀(开发期从 bin 目录运行, 仓库根在若干级之上)。
// 解码经 infra::texture(格式分派: png/jpg/bmp/webp/svg); 冷路径一次加载,
// 失败返回 nullptr(控件降级为不绘制/占位)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Image.hpp>

#include <memory>
#include <string_view>

namespace caelum::ui {

/**
 * @brief 解析并解码图片资产(图标名或相对路径).
 * @param NameOrPath 图标名("folder")或相对路径("bg/bg.png", 可含扩展名)
 * @param SvgRasterWidth SVG 光栅化目标宽度(图标建议 ≥ 128 保证清晰度)
 * @return 解码后的 RGBA8 图片; 全部候选失败返回 nullptr
 */
[[nodiscard]] PICTOR_CORE_API std::shared_ptr<Image> loadImageAsset(
    std::string_view NameOrPath, uint32_t SvgRasterWidth = 256);

/**
 * @brief 加载文本资产(相对路径或绝对路径; 与图片资产同候选规则).
 * @param NameOrPath 相对路径("docs/readme.md")或绝对路径
 * @param Encoding 声明编码(utf-8/utf-16le/utf-16be/gbk...); BOM 优先;
 *        未支持编码降级按 utf-8 读取
 * @param OutEncoding 实际采用的编码(可为 nullptr)
 * @return 文本内容; 全部候选失败返回空串
 */
[[nodiscard]] PICTOR_CORE_API std::string loadTextFileAsset(
    std::string_view NameOrPath, std::string const& Encoding, std::string* OutEncoding = nullptr);

} // namespace caelum::ui
