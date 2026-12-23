#pragma once
// ============================================================================
// UI.hpp — UI 绘制协议(窗口 / 渲染控件 / 绘制列表)
// ============================================================================
//
// mirfak 的 UI 子系统是渲染结构, 不是控件框架(控件树/布局/交互在 caelum):
//   UIVertex/UIDrawCommand/UIDrawList —— 生产端写、渲染端读的唯一数据形态;
//   UISubmission                        —— 多窗口/多面板的一帧提交;
//   EUIMode                             —— 保留模式(复用缓冲)/立即模式(每帧重建)。
//
// 顶点布局与 caelum::ui::UIDrawList 对齐(位置/UV/色), 使 caelum 适配层可
// 零拷贝转换(适配层为可选子模块 MirfakCaelumBackend)。

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include <infra/math/Color.hpp>

namespace pictor::mirfak::ui {

/** @brief 逻辑像素矩形(与顶点同空间, Y 向下)。 */
struct Rect
{
    float X{0}, Y{0}, Width{0}, Height{0};

    [[nodiscard]] constexpr float right() const noexcept { return X + Width; }
    [[nodiscard]] constexpr float bottom() const noexcept { return Y + Height; }
};

/** @brief UI 顶点: 位置(逻辑坐标)/UV(0..1)/调制色(线性)。 */
struct UIVertex
{
    float X{0}, Y{0};
    float U{0}, V{0};
    float R{1}, G{1}, B{1}, A{1};
};

/** @brief 一次绘制命令(一段顶点/索引 + 裁剪 + 着色器参数)。 */
struct UIDrawCommand
{
    uint32_t FirstVertex{0}, VertexCount{0};
    uint32_t FirstIndex{0}, IndexCount{0};
    std::optional<Rect> Clip;          // 根空间裁剪矩形(nullopt = 不裁剪, 走 scissor)
    uint32_t TextureSlot{0};           // 0 = 白图
    uint32_t ShaderId{0};              // 0 = 内建 ui_rect
    float CornerRadius{0};             // 圆角半径(逻辑像素)
    bool Textured{false};
};

struct UIDrawList
{
    std::vector<UIVertex> Vertices;
    std::vector<uint32_t> Indices;
    std::vector<UIDrawCommand> Commands;
    // Changed 跨线程归属契约(评审修复; 不采用原子 —— 原子会使本结构不可
    // 拷贝, 破坏帧包按值拷贝):
    //   * 生产端(游戏/逻辑线程)每帧重写自己持有的原件: 立即模式恒 true
    //     (ImmediateContext::begin), 保留模式由适配层按内容是否变更写
    //     !ReuseBuffers(CaelumMirfakBackend::endFrame → MergeToDrawList 透传);
    //   * 帧包按值拷贝(深拷贝)把列表送往渲染线程(Game::tick →
    //     FramePacket.Ui); 渲染线程只读自己副本的 Changed 做复用判定
    //     (SceneRenderGraph::build / UIRenderer::prepare);
    //   * 双方各自独占对象, 不存在跨线程写同一对象 —— 任何一侧都不得清除
    //     对方持有的对象的 Changed(旧"record 后由调用方清 Changed"约定作废,
    //     生产端每帧重写使清除无必要且有跨线程写风险)。
    bool Changed{true};

    /** @brief 清空但保留容量(帧间复用, 稳态零分配)。 */
    void clear() noexcept
    {
        Vertices.clear();
        Indices.clear();
        Commands.clear();
    }

    /** @brief 调试合同: 顶点有限/索引成三角形/命令区间连续。 */
    [[nodiscard]] bool validate() const noexcept;
};

/** @brief 一帧 UI 提交(多绘制列表, 按序绘制)。 */
struct UISubmission
{
    std::vector<UIDrawList> DrawLists;
};

enum class EUIMode : uint8_t { Immediate, Retained };

/** @brief 追加一个矩形到绘制列表(顶点 4 + 索引 6, 命令自动分段)。 */
void pushRect(UIDrawList& List, Rect Bounds, infra::LinearColor4D Color,
              std::optional<Rect> Clip = std::nullopt,
              float CornerRadius = 0, uint32_t TextureSlot = 0, bool Textured = false);

} // namespace pictor::mirfak::ui
