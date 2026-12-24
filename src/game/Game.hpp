#pragma once
// ============================================================================
// Game.hpp — 游戏模块入口
// ============================================================================
//
// Game 由引擎初始化末段拉起(Initializer 的 GameplaySubsystem, Stage::Gameplay,
// 硬依赖 renderer —— 保证窗口 / RHI / mirfak 渲染服务已就绪)。
// 职责边界(与渲染器分工):
//   * Game 提供场景数据与每帧逻辑: Sponza 静态场景(资产管线导入 + mirfak
//     装配)、太阳东升西落(时间系统 → 灯光/环境/天空/雾)、天气(降雨参数)、
//     相机控制、UI 状态机(开始界面 → 主场景);
//   * 渲染由 mirfak::RenderService 执行(独立渲染线程), Game 只在帧末非阻塞
//     投递一次(submitFrame; 随帧包传递累计时间与帧时长 —— 帧时钟通道);
//   * UI 全部由 JSON 描述文件驱动(assets/ui/start_menu.json +
//     assets/ui/hud_panel.json), 事件经 UIHandlerRegistry 按名字串接线,
//     无硬编码控件树;
//   * 输入经引擎外壳(Initializer)以 GameInput 传入(指针 + 键位掩码)。

#include <infra/math/Transform.hpp>
#include <infra/math/Vector.hpp>
#include <infra/platform/PlatformTypes.hpp>   // KeyMask / EKey / hasKey

#include <mirfak/scene/Scene.hpp>
#include <mirfak/scene/DebugDraw.hpp>
#include <mirfak/ui/UI.hpp>

#include <cstdint>
#include <chrono>
#include <memory>
#include <string>

namespace caelum::ui {
class UIRoot;
class Widget;
class TextWidget;   // JSON 类型名 "TextBlock"
class Slider;
class Checkbox;
} // namespace caelum::ui

namespace pictor {
class UISubsystem;   // 引擎 UI 子系统(平台窗口绑定/schema 应用; GameModule 注入)

/** @brief 引擎外壳注入的每帧输入快照(平台无关, 由 Game 映射到 UI/相机控制)。 */
struct GameInput {
    float MouseX{0};
    float MouseY{0};
    bool  LeftPressed{false};   // 本帧按下(点击)
    bool  LeftHeld{false};      // 按住(拖拽)
    float ScreenWidth{0};       // 窗口逻辑点尺寸(0 = 未知 → 回退 UI 根边界/交换链)
    float ScreenHeight{0};
    // 评审新增 2026-12-24(相机控制): 右键(视角旋转)+ 相对位移 + 按住键位。
    bool  RightPressed{false};
    bool  RightHeld{false};
    float RelX{0};
    float RelY{0};
    infra::KeyMask HeldKeys{};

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
     * @brief 导入 Sponza(OBJ+MTL 资产管线)→ mirfak 装配 → 组装场景
     *        (网格实例/太阳/相机/天空/雾/雨)+ 加载 UI JSON(开始界面 +
     *        控制面板)。失败时已创建的部分资源会被释放。
     * @return 成功为 true
     */
    bool initialize();

    /**
     * @brief 主循环单帧: 状态机(开始界面/主场景)+ 相机控制 + 时间系统 +
     *        天气 + UI 同步 + 提交渲染。
     * @param DeltaSeconds 距上一帧的秒数
     * @param Input        本帧输入快照(指针/键位; 窗口逻辑坐标)
     */
    void tick(float DeltaSeconds, GameInput const& Input);

    /**
     * @brief 释放场景数据与 UI 树(幂等)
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
    // ---- 状态机 ----
    enum class EGameState : uint8_t { Boot, MainMenu, InGame };
    EGameState State{EGameState::Boot};

    // ---- 资产与场景 ----
    bool loadSponzaAssets();      // 资产管线导入 OBJ+MTL 并解出 IR
    void buildSponzaScene();      // importStaticScene 装配 + 环境初值
    void applyTimeOfDay();        // 时间 → 太阳/环境/天空/雾
    void applyRain();             // 雨状态 → RainComponent

    // ---- 每帧逻辑 ----
    void update(float DeltaSeconds, GameInput const& Input);
    void updateCamera(float DeltaSeconds, GameInput const& Input);
    void updateTimeOfDay(float DeltaSeconds);
    void syncUiFromState();       // 游戏状态 → UI 控件值(单向, 避免反馈环)

    // ---- UI(JSON 驱动) ----
    void loadUI();
    void shutdownUI() noexcept;
    void registerHandlers();
    void enterMainScene();
    void backToMenu();
    std::unique_ptr<caelum::ui::Widget> loadUiTree(char const* JsonPath,
                                                    std::string const& WindowTitle);

    // ---- 时间系统(游戏层; 太阳东升西落) ----
    [[nodiscard]] float sunElevationRad() const noexcept;   // 正 = 白昼
    [[nodiscard]] float sunAzimuthRad() const noexcept;     // 东(0)→ 天顶 → 西(π)
    [[nodiscard]] infra::Vec3f sunDirection() const noexcept;  // 指向太阳(世界)

    // ---- 场景数据(Game 拥有; 渲染器只消费) ----
    mirfak::scene::Scene Scene;
    mirfak::scene::DebugDrawList Debug;

    // ---- 状态(时间/天气/相机) ----
    float TimeOfDayHour{9.0f};       // 0..24
    bool  TimeAutoAdvance{false};    // 自动流动开关
    float TimeSpeed{0.25f};          // 自动流动速度(小时/秒)
    bool  RainEnabled{false};
    float RainIntensity{0.5f};       // 0..1
    float CameraSpeed{5.0f};         // 米/秒(UI 可调)
    // 初始取景(Sponza 0.01 缩放后 x[-19,18] y[-1,14] z[-12,11]; 庭院长轴 X):
    // 站在庭院中部沿长轴看向另一端。
    float Yaw{-1.5708f}, Pitch{-0.05f};
    infra::Vec3f CamPos{1.0f, 3.0f, 1.0f};

    // ---- caelum 保留模式 UI ----
    caelum::ui::UIRoot* UIRootPtr{nullptr};
    mirfak::ui::UIDrawList* RetainedList{nullptr};   // caelum→mirfak 平移后的本帧列表
    UISubsystem* UISub{nullptr};                     // 窗口 schema 应用/平台绑定(可空)
    bool UIReady{false};                             // 两棵 UI 树是否已挂接
    std::unique_ptr<caelum::ui::Widget> MenuTree;    // 开始界面(挂接在 UIRoot 下)
    std::unique_ptr<caelum::ui::Widget> HudTree;     // 控制面板(挂接在 UIRoot 下)
    caelum::ui::Widget* MenuRootWidget{nullptr};
    caelum::ui::Widget* HudRootWidget{nullptr};
    // HUD 控件引用(JSON 建树后按 id 查找; 状态同步用)
    caelum::ui::Slider*   TimeSlider{nullptr};
    caelum::ui::Slider*   RainSlider{nullptr};
    caelum::ui::Slider*   SpeedSlider{nullptr};
    caelum::ui::Checkbox* RainToggle{nullptr};
    caelum::ui::Checkbox* AutoTimeToggle{nullptr};
    caelum::ui::TextWidget* TimeLabel{nullptr};
    caelum::ui::TextWidget* FpsLabel{nullptr};

    // ---- 帧统计 ----
    uint64_t FrameIndex{0};
    double ElapsedSeconds{0.0};     // 累计时间(帧时钟通道; 帧率无关动画时间源)
    bool Initialized{false};
    bool SyncingUI{false};          // 状态 → UI 同步中(抑制 UI 事件反馈环)
    GameInput LastInput{};          // 上一帧输入快照(评审 P0-3: 控制窗口变更判定)

    // ---- FPS 统计(诊断; 每秒滑动窗口) ----
    double RenderFps{0.0};
    double TickFps{0.0};
    uint64_t TickCounter{0};
    uint64_t LastConsumedFrames{0};
    std::chrono::steady_clock::time_point FpsWindowStart{};
    uint32_t FpsLogCount{0};
};

} // namespace pictor
