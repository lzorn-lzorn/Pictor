// Grid.hpp — 网格面板(规格 Grid): 行/列定义(Auto/Fixed/Star) + 跨度.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/layout/GridSlot.hpp>
#include <caelum/widgets/Widget.hpp>

#include <string>
#include <vector>

namespace caelum::ui {

// 轨道模式(规格 GridTrack mode).
enum class ETrackMode : uint8_t {
    Auto,   // 按内容测量
    Fixed,  // 固定像素
    Star,   // 按权重均分剩余
};

// 轨道定义.
struct GridTrack {
    ETrackMode Mode{ETrackMode::Auto};
    float Size{0};       // Fixed: 像素
    float Weight{1.0f};  // Star: 权重

    friend bool operator==(GridTrack const&, GridTrack const&) noexcept = default;
};

class PICTOR_CORE_API Grid : public PanelWidget
{
public:
    Grid() = default;

    // 行/列定义(空 = 全部 Auto).
    void setRowDefinitions(std::vector<GridTrack> Value);
    [[nodiscard]] std::vector<GridTrack> const& rowDefinitions() const noexcept { return Rows; }
    void setColumnDefinitions(std::vector<GridTrack> Value);
    [[nodiscard]] std::vector<GridTrack> const& columnDefinitions() const noexcept { return Columns; }

    // 间距.
    void setRowGap(float Value);
    [[nodiscard]] float rowGap() const noexcept { return RowGap; }
    void setColumnGap(float Value);
    [[nodiscard]] float columnGap() const noexcept { return ColumnGap; }

    // 添加子控件并返回其 GridSlot.
    GridSlot& addChildToGrid(std::unique_ptr<Widget> Child);

    // 加载校验: 行列越界 / span 越界 / 单元格重叠 → 错误列表.
    [[nodiscard]] std::vector<std::string> validateStructure() override;

protected:
    std::unique_ptr<PanelSlot> createSlot(std::unique_ptr<Widget> Child) override;
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void arrangeChildren(Rect Content) override;

private:
    // 解析轨道尺寸(Auto 测量两遍: 先量 Auto/Fixed, Star 分剩余).
    struct TrackLayout {
        std::vector<float> Offsets;  // 每轨道起点
        std::vector<float> Sizes;    // 每轨道尺寸
    };
    [[nodiscard]] TrackLayout computeTracks(std::vector<GridTrack> const& Definitions,
                                            float Available, float Gap,
                                            std::span<float const> Measured) const;

    std::vector<GridTrack> Rows;
    std::vector<GridTrack> Columns;
    float RowGap{0};
    float ColumnGap{0};
    // 测量复用缓冲.
    mutable std::vector<float> RowMeasured;
    mutable std::vector<float> ColumnMeasured;
};

} // namespace caelum::ui
