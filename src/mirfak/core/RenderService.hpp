#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// RenderService.hpp — 渲染服务门面(实时路径)
// ============================================================================
//
// RenderService 是 mirfak 面向引擎/游戏层的唯一入口(实时窗口渲染):
//   initialize()       须在 rhi::RhiSystem 就绪后调用(引擎 RendererSubsystem
//                      负责窗口 + RhiSystem; 本服务只消费其设备/交换链/槽位),
//                      创建设备侧缓存与帧编排;
//   startRenderThread() 启动独立渲染线程(initialize 之后、首帧提交之前);
//   submitFrame()      游戏线程投递帧包(SceneSubmission move + UI + 设置
//                      快照 + 帧号; 非阻塞, 队列满返回 false 丢帧);
//   lastFrameStatus()  最近完成帧状态(渲染线程写, 游戏线程可读);
//   enqueueResize()    游戏线程投递尺寸变化(渲染线程帧首消费并调
//                      RhiSystem::onResize);
//   stopRenderThread() 投递哨兵帧并 join(幂等; shutdown 内部亦调用);
//   shutdown()         逆序释放设备侧缓存(RHI 仍由引擎关闭)。
//
// 线程模型(W4): 录制已从游戏线程迁到专用渲染线程(RenderThread)。渲染线程
// 是 RhiSystem 全部帧接口(beginFrame / commandList / submitFrame / onResize)
// 的唯一使用者; 主线程只投递帧包/resize/读状态, 事件泵与 watchdog 心跳不受
// 影响。离线/单线程路径(OfflineSession)不经过本服务。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <optional>

#include <mirfak/core/FramePacket.hpp>
#include <mirfak/core/RenderSettings.hpp>

namespace pictor::mirfak {

class RenderBackend;
class RenderThread;

namespace scene { struct SceneSubmission; }
namespace ui { struct UISubmission; }

enum class EFrameStatus : uint8_t
{
    Rendered,           // 已录制并提交
    Skipped,            // 无可用槽位/交换链过期(等待重建; 引擎层 RenderModule 自愈)
    // 评审修复(2026-12-24): 保留值 —— recordFrame 不会产生该状态: RhiSystem::
    // beginFrame 无法区分 OutOfDate 与"无槽位"(统一返回 nullopt → Skipped),
    // 交换链重建由引擎层基于 Skipped 的自愈逻辑驱动。消费方(Game.cpp:250 /
    // RenderModule.cpp:104)仍引用此枚举值, 删除会破坏其编译 —— 故保留并
    // 标注废弃语义(其分支按 Skipped 同等处理, 语义自洽)。
    SwapchainOutOfDate, // [已废弃语义] recordFrame 不产生; 保留供消费方兼容
    DeviceLost          // 设备丢失, 需要整体重建
};

class PICTOR_CORE_API RenderService
{
public:
    static RenderService& self() noexcept;

    RenderService(RenderService const&) = delete;
    RenderService& operator=(RenderService const&) = delete;

    /** @brief 初始化设备侧缓存(要求 rhi::RhiSystem 已初始化)。 */
    bool initialize(RenderSettings const& Settings);

    /** @brief 停渲染线程并逆序释放缓存; 幂等。 */
    void shutdown() noexcept;

    [[nodiscard]] bool isInitialized() const noexcept;

    /**
     * @brief 启动独立渲染线程(initialize 之后调用; 幂等)。
     * @return 成功(或已在运行)为 true; 未初始化/启动失败为 false
     */
    bool startRenderThread();

    /**
     * @brief 投递哨兵帧并 join 渲染线程(幂等; 之后无新录制)。
     * @note 必须在 RhiSystem::shutdown 之前、且主线程触碰任何 GPU 资源之前
     *       调用(shutdown 内部亦会调用, 供省略场景兜底)。
     */
    void stopRenderThread() noexcept;

    /**
     * @brief 游戏线程投递一帧(非阻塞; 移动消费)。
     * @param Submission 场景帧交换包(move 进帧包, 渲染线程独占)
     * @param Ui         本帧 UI 提交(move 进帧包; 须为游戏线程构建的拷贝)
     * @param FrameNumber 全局帧号(上传槽位取模)
     * @param TimeSeconds 累计时间, 秒(帧级 UBO FrameParams.y; 太阳等动画时间源)
     * @param DeltaSeconds 本帧时长, 秒(雨滴等帧率无关模拟)
     * @return true = 已入队; false = 帧包队列满(丢帧)或渲染线程未运行
     */
    [[nodiscard]] bool submitFrame(scene::SceneSubmission Submission,
                                   ui::UISubmission Ui,
                                   uint64_t FrameNumber,
                                   float TimeSeconds = 0.0f,
                                   float DeltaSeconds = 0.0f);

    /**
     * @brief 帧包环是否有空槽(评审 2026-12-22 实机优化): 游戏线程构建帧包
     *        前查询; 满环时跳过构建与投递, 避免被拒路径的列表销毁 churn
     *        (见 RenderThread::hasCapacity). 线程未运行时返回 false(拒绝).
     */
    [[nodiscard]] bool hasFrameCapacity() const noexcept;

    /**
     * @brief 渲染线程已消费的帧包总数(FPS 计量的真实口径, 见
     *        RenderThread::consumedFrames).
     */
    [[nodiscard]] uint64_t consumedFrames() const noexcept;

    /**
     * @brief 最近完成帧状态(渲染线程写, 游戏线程可读)。
     * @note 异步语义: 反映上一完成帧而非本帧提交; 线程未启动时为 Skipped。
     */
    [[nodiscard]] EFrameStatus lastFrameStatus() const noexcept;

    /**
     * @brief 游戏线程投递窗口尺寸变化(渲染线程帧首消费并调 RhiSystem::onResize;
     *        多次投递合并为最新尺寸)。
     */
    void enqueueResize(uint32_t Width, uint32_t Height);

    void setSettings(RenderSettings Settings);
    [[nodiscard]] RenderSettings const& settings() const noexcept;

    /**
     * @brief UI 逻辑尺寸(逻辑点; 0 = 与交换链像素一致 → DPI=1 约定).
     * @note 每帧可调; 不推进设置版本(不进帧图计划缓存键), 仅影响本帧 View.
     */
    void setUILogicalSize(uint32_t Width, uint32_t Height) noexcept;

    /**
     * @brief UI 逻辑点 → 像素缩放(Retina 屏幕 DpiScale; 每帧可调, 游戏线程
     *        调用, 随下一帧包快照传递)。默认 1.0。
     */
    void setUIDpiScale(float DpiScale) noexcept;

    /** @brief 设备失效时清空全部 GPU 侧缓存(资产 CPU 副本保留)。 */
    void invalidateDeviceResources() noexcept;

    /** @brief 设备侧缓存集(网格/材质/着色器等注册入口)。 */
    [[nodiscard]] RenderBackend& backend() noexcept;

    /** @brief 最近读回帧的 GPU 时长(时间戳 copyQueryResults 异步读回; 尚无数据/不支持/设备丢失时为 nullopt)。 */
    [[nodiscard]] std::optional<double> lastGpuFrameTimeNs() const noexcept;

private:
    RenderService();
    ~RenderService();

    friend class RenderThread;

    /**
     * @brief 渲染线程一帧录制(RhiSystem 全流程 + resize 消费 + 帧首维护;
     *        仅 RenderThread::run 调用, 任意其他线程禁止)。
     */
    EFrameStatus recordFrame(FramePacket Packet);

    struct Impl;
    std::unique_ptr<Impl> Impl;
};

} // namespace pictor::mirfak
