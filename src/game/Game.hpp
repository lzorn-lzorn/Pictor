#pragma once
// ============================================================================
// Game.hpp — 游戏模块入口
// ============================================================================
//
// Game 由引擎初始化末段拉起(Initializer 的 GameplaySubsystem, Stage::Gameplay,
// 硬依赖 renderer —— 保证窗口 / RHI / mirfak 渲染服务已就绪)。
// 职责边界(与渲染器分工):
//   * Game 提供场景数据: 网格实例 / 灯光 / 相机 / 天空 / 调试线 + 每帧逻辑
//     更新与 UI 绘制数据(caelum 保留模式, assets/ui/test_ui1.json);
//   * 渲染由 mirfak::RenderService 执行(独立渲染线程), Game 只在帧末非阻塞
//     投递一次(submitFrame);
//   * 输入经引擎外壳(Initializer)以 GameInput 传入。

#include <infra/math/Transform.hpp>
#include <infra/math/Vector.hpp>

#include <mirfak/scene/Scene.hpp>
#include <mirfak/scene/DebugDraw.hpp>
#include <mirfak/ui/UI.hpp>

#include <cstdint>
#include <chrono>
#include <memory>

namespace caelum::ui {
class UIRoot;
class Widget;
class TextWidget;
} // namespace caelum::ui

namespace pictor {
class UISubsystem;   // 引擎 UI 子系统(平台窗口绑定/schema 应用; GameModule 注入)

/** @brief 引擎外壳注入的每帧输入快照(平台无关, 由 Game 映射到 UI 输入)。 */
struct GameInput {
    float MouseX{0};
    float MouseY{0};
    bool  LeftPressed{false};   // 本帧按下(点击)
    bool  LeftHeld{false};      // 按住(拖拽)
    float ScreenWidth{0};       // 窗口逻辑点尺寸(0 = 未知 → 回退 UI 根边界/交换链)
    float ScreenHeight{0};

    // 评审 P0-3: 逐帧比较判定"控制窗口内容是否变化" → 决定保留模式缓冲
    // 能否复用(此前每帧 Changed=true 使保留模式被架空).
    friend constexpr bool operator==(GameInput const&, GameInput const&) noexcept = default;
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
     * @brief 挂接 caelum UIRoot 与保留模式绘制列表(GameModule 跨模块接线注入;
     * ui 缺失时保持 nullptr, 回落为无 UI 渲染)
     * @param Ui UI 子系统(窗口 schema 应用/平台绑定; 可为 nullptr)
     */
    void setUIRoot(caelum::ui::UIRoot* Root, mirfak::ui::UIDrawList* RetainedList,
                   UISubsystem* Ui = nullptr) noexcept;

private:
    void update(float DeltaSeconds);
    // caelum 保留模式 UI: JSON 建树(test_ui1.json) + 处理器注册.
    void loadUI();
    void shutdownUI() noexcept;
    // 输入 → UI 事件注入(指针按下/抬起/移动).
    void injectUIInput(GameInput const& Input);

    // ---- 场景数据(Game 拥有; 渲染器只消费) ----
    mirfak::scene::Scene Scene;
    mirfak::scene::MeshHandle CubeMesh;
    mirfak::scene::MeshHandle SphereMesh;
    mirfak::scene::MeshHandle PlaneMesh;
    mirfak::scene::DebugDrawList Debug;

    // ---- caelum 保留模式 UI ----
    caelum::ui::UIRoot* UIRootPtr{nullptr};
    mirfak::ui::UIDrawList* RetainedList{nullptr};   // caelum→mirfak 平移后的本帧列表
    UISubsystem* UISub{nullptr};                     // 窗口 schema 应用/平台绑定(可空)
    bool UIReady{false};                             // 保留模式树是否已挂接(树所有权归 UIRoot)
    std::unique_ptr<caelum::ui::Widget> UITree;      // 树所有权(挂接在 UIRoot 下)

    // ---- 演示状态 ----
    float SpinAngle{0.0f};
    float SpinSpeed{1.0f};
    uint64_t FrameIndex{0};
    bool Initialized{false};
    GameInput LastInput{};      // 上一帧输入快照(评审 P0-3: 控制窗口变更判定)

    // ---- FPS 统计(诊断; 每秒滑动窗口) ----
    double RenderFps{0.0};
    double TickFps{0.0};
    uint64_t TickCounter{0};
    uint64_t LastConsumedFrames{0};
    std::chrono::steady_clock::time_point FpsWindowStart{};
    uint32_t FpsLogCount{0};
    caelum::ui::TextWidget* FpsLabel{nullptr};   // test_ui1.json 的 fpsLabel(界面显示)
};

} // namespace pictor
