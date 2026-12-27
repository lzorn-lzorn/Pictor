// ============================================================================
// AtlasPacker.hpp — 确定性图集打包(货架算法 + 边缘挤出)
// ============================================================================
//
// [定位]
//   纹理烹饪的图集合成: 把一组命名 RGBA8 图像打包进单张图集并记录区域。
//   纯确定性函数: 输入排序 (面积降序, 名称升序) + 货架贪婪放置, 相同输入
//   恒产出逐字节相同的图集。
//
// [布局语义]
//   每张图占一个"槽位" = 内容 + 四周各 Padding 像素。Region 记录内容区
//   左上角 (X, Y) 与尺寸; 图集内相邻槽位边缘恰好相接(半开区间不相交)。
//   Extrude = true 时把内容边缘像素复制进四周 Padding 边框(钳制采样)。

#pragma once
#include <infra/asset/cooktexture/ImageCook.hpp>
#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace infra::cooktexture {

/** @brief 图集内一个区域(内容区, 不含 Padding 边框)。 */
struct PICTOR_CORE_API AtlasRegion {
    std::string Name;
    uint32_t X{0};
    uint32_t Y{0};
    uint32_t Width{0};
    uint32_t Height{0};
};

/** @brief 图集结果: RGBA8 像素 + 区域表。 */
struct PICTOR_CORE_API AtlasImage {
    uint32_t Width{0};
    uint32_t Height{0};
    std::vector<uint8_t> Rgba;        ///< RGBA8, 长度 = Width * Height * 4
    std::vector<AtlasRegion> Regions; ///< 与打包排序一致(面积降序, 名称升序)
};

/** @brief 打包选项。 */
struct PICTOR_CORE_API AtlasPackOptions {
    uint32_t Padding{2};     ///< 内容四周留白像素
    uint32_t MaxWidth{4096}; ///< 图集宽度上限
    uint32_t MaxHeight{4096};///< 图集高度上限
    bool Extrude{true};      ///< 是否把边缘像素复制进 Padding 边框
};

/**
 * @brief 打包图集(货架算法, 纯确定性)。
 * @param Images (名称, 图像) 列表; 名称重复、图像尺寸/像素不匹配、任何槽位
 *        超出 MaxWidth/MaxHeight 时返回错误
 * @param Options 打包选项; MaxWidth/MaxHeight 为 0 时返回错误
 * @return 图集; 空输入返回 0x0 空图集
 */
[[nodiscard]] PICTOR_CORE_API std::expected<AtlasImage, std::string> packAtlas(
    std::vector<std::pair<std::string, ImageBuffer>> const& Images,
    AtlasPackOptions const& Options);

/**
 * @brief 序列化为二进制 ADT 对象
 *        { w: uint, h: uint, rgba: binary, regions: [{name,x,y,w,h}] }。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
serializeAtlas(AtlasImage const& Atlas);

/** @brief 反序列化(全量界内校验: 尺寸上限、像素长度、区域范围)。 */
[[nodiscard]] PICTOR_CORE_API std::expected<AtlasImage, std::string>
deserializeAtlas(std::span<std::byte const> Bytes);

} // namespace infra::cooktexture
