// DrawList.hpp — 绘制列表(UI 内核产出、渲染器消费的唯一数据形态, §4.1).
//
// 结构语义与参考实现一致:
//   * UIVertex 位置为逻辑坐标, UV 为图集坐标, Tint 为 RGBA 调制色;
//   * UIDrawBatch 按 (Texture, Clip) 分段, 索引区间连续覆盖;
//   * TextureHandle{0} 约定为纯色白图(实心图元);
//   * validate() 为调试合同(有限性/三角形完整/批次连续覆盖).

#pragma once

#include <caelum/UiTypes.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace caelum::ui {

struct TextureHandle
{
    std::uint64_t Value{};
    friend constexpr bool operator==(TextureHandle const&, TextureHandle const&) noexcept = default;
};

struct UIVertex
{
    Point Position;
    Point UV;
    Color Tint;
};

struct UIDrawBatch
{
    std::uint32_t FirstIndex{};
    std::uint32_t IndexCount{};
    TextureHandle Texture;
    // 裁剪矩形: **根空间 AABB**(与顶点同空间, 已在 PushClip 时烘焙变换并与
    // 父裁剪相交; 评审 P2-5); nullopt = 不裁剪.
    std::optional<Rect> Clip;
};

struct UIDrawList
{
    std::vector<UIVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<UIDrawBatch> Batches;

    // 清空但保留容量(帧间复用, 稳态零分配 §15.2).
    void Clear() noexcept
    {
        Vertices.clear();
        Indices.clear();
        Batches.clear();
    }

    // 调试合同: 顶点有限性 / 索引成三角形 / 批次连续覆盖(参考实现原样).
    void Validate() const;
};

// ---- 纹理协议(RGBA8 直通 alpha; 整张/子矩形更新, §4.5) ----
struct UITextureData
{
    std::uint32_t Width{};
    std::uint32_t Height{};
    std::span<std::uint8_t const> Pixels;   // 长度 = Width * Height * 4
};

struct UITextureUpdate
{
    std::uint32_t X{}, Y{}, Width{}, Height{};
    std::span<std::uint8_t const> Pixels;   // 长度 = Width * Height * 4
};

// 帧信息(渲染器 canBeginFrame 消费; LogicalSize 供 DPI 换算, §3.5).
struct UIFrameInfo
{
    Size LogicalSize;
    Size PixelSize;
    Color ClearColor;
};

// 渲染变换: 仅影响渲染与命中(缩放/旋转/平移/轴心), 不影响布局(§2.1).
struct RenderTransform
{
    Vec2f Scale{1, 1};
    float Rotation{0};
    Vec2f Translation{0, 0};
    Vec2f Pivot{0, 0};   // 归一化轴心 (0..1)

    [[nodiscard]] bool IsIdentity() const noexcept
    {
        return Scale == Vec2f{1, 1} && Rotation == 0 && Translation == Vec2f{0, 0};
    }

    friend constexpr bool operator==(RenderTransform const&, RenderTransform const&) noexcept = default;
};

} // namespace caelum::ui
