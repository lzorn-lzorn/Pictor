#pragma once
// ============================================================================
// Game.hpp — 游戏模块入口
// ============================================================================
//
// Game 由引擎初始化末段拉起(Initializer 的 GameplaySubsystem, Stage::Gameplay,
// 硬依赖 renderer —— 保证窗口 / RHI / mirfak 渲染服务已就绪)。
// 职责边界(与渲染器分工):
//   * Game 提供场景数据: 网格实例 / 灯光 / 相机 / 天空 / 调试线 + 每帧逻辑
//     更新与 UI 绘制数据(立即模式);
//   * 渲染由 mirfak::RenderService 执行(独立渲染线程: RDG 构图 → 录制 →
//     RhiThread 提交), Game 只在帧末非阻塞投递一次(submitFrame);
//   * 输入经引擎外壳(Initializer)以 GameInput 传入。
//
//   initialize(): 注册演示网格, 组装场景;
//   tick(dt, Input): 逻辑更新(旋转/轨道) + UI 构建(输入驱动) + 提交渲染;
//   shutdown(): 释放场景数据(GPU 资产由渲染服务在逆拓扑中随 renderer 关闭).

#include <infra/math/Transform.hpp>
#include <infra/math/Vector.hpp>

#include <mirfak/scene/Scene.hpp>
#include <mirfak/scene/DebugDraw.hpp>
#include <mirfak/ui/Immediate.hpp>

#include <cstdint>
#include <memory>

namespace caelum::ui {
class UiRoot;
class Widget;
class ImageWidget;
class TextWidget;
} // namespace caelum::ui

namespace pictor {

/** @brief 引擎外壳注入的每帧输入快照(平台无关, 由 Game 映射到 UI 输入)。 */
struct GameInput {
    float MouseX{0};
    float MouseY{0};
    bool  LeftPressed{false};   // 本帧按下(点击)
    bool  LeftHeld{false};      // 按住(拖拽)
    float ScreenWidth{0};       // 窗口逻辑点尺寸(0 = 未知 → 回退 UI 根边界/交换链)
    float ScreenHeight{0};
};

class Game {
public:
    Game() = default;
    ~Game() = default;

    Game(Game const&) = delete;
    Game& operator=(Game const&) = delete;

    /**
     * @brief 注册网格资产并组装场景(网格/灯光/相机/天空/调试线)
     * @return 成功为 true; 失败时已创建的部分资源会被释放
     */
    bool initialize();

    /**
     * @brief 主循环单帧: 逻辑更新 + UI 构建 + 提交渲染
     * @param DeltaSeconds 距上一帧的秒数
     * @param Input        本帧指针输入(窗口逻辑坐标)
     */
    void tick(float DeltaSeconds, GameInput const& Input);

    /**
     * @brief 释放场景数据(幂等)
     */
    void shutdown() noexcept;

    /**
     * @brief 挂接 caelum UiRoot 与保留模式绘制列表(GameModule 跨模块接线注入;
     * ui 缺失时保持 nullptr, 回落到立即模式 UI)
     */
    void setUiRoot(caelum::ui::UiRoot* Root, mirfak::ui::UIDrawList* RetainedList) noexcept;

private:
    void update(float DeltaSeconds);
    [[nodiscard]] mirfak::ui::UISubmission buildUI(GameInput const& Input);
    // caelum 保留模式 UI: JSON 建树 + 事件接线 + 能力演示状态(渲染提交待
    // M2b 适配器, 立即模式窗口为当前可见预览)
    void loadUi();
    void shutdownUi() noexcept;
    void updateUi(float DeltaSeconds);
    void syncUiState();
    void appendImmediateUi(mirfak::ui::UIDrawList& Merged, GameInput const& Input);
    void cycleFillMode();
    void togglePanelVisibility();
    void toggleRotate();
    void cycleBadgePreset();
    void cycleOpacity();

    // ---- 场景数据(Game 拥有; 渲染器只消费) ----
    mirfak::scene::Scene Scene;
    mirfak::scene::MeshHandle CubeMesh;
    mirfak::scene::MeshHandle SphereMesh;
    mirfak::scene::MeshHandle PlaneMesh;
    mirfak::scene::DebugDrawList Debug;
    mirfak::ui::ImmediateContext UI;

    // ---- caelum 保留模式 UI ----
    caelum::ui::UiRoot* UiRootPtr{nullptr};
    mirfak::ui::UIDrawList* RetainedList{nullptr};   // caelum→mirfak 平移后的本帧列表
    bool UiReady{false};                             // 保留模式树是否已挂接(树所有权归 UiRoot)
    std::unique_ptr<caelum::ui::Widget> UiTree;   // 树所有权(挂接在 UiRoot 下)
    // 接线期缓存的控件指针(树存活期内有效; 能力演示状态驱动)
    caelum::ui::Widget* CapPanel{nullptr};
    caelum::ui::Widget* BadgeWidget{nullptr};
    caelum::ui::ImageWidget* Icon{nullptr};
    caelum::ui::TextWidget* StateText{nullptr};
    // 能力演示状态
    int FillModeIndex{0};          // stretch → repeat → center
    int VisibilityIndex{0};        // visible → hidden → collapsed
    int BadgePresetIndex{0};       // center → bottomRight → topLeft
    int OpacityIndex{0};           // 1.0 → 0.35 → 0.7
    bool RotateEnabled{false};
    float BadgeAngle{0.0f};

    // ---- 演示状态 ----
    float SpinAngle{0.0f};
    float SpinSpeed{1.0f};      // 由 UI 滑条驱动(0..4)
    uint64_t FrameIndex{0};
    bool Initialized{false};
};

} // namespace pictor
