#pragma once
// ============================================================================
// RenderThread.hpp — RenderService 专用渲染线程(帧包队列 + 主循环)
// ============================================================================
//
// 职责:
//   * 三槽位帧包轮转队列: 游戏线程写空闲槽, 渲染线程按序消费; 满则
//     submitFrame 返回 false(丢帧, 不阻塞主线程);
//   * 条件变量驱动的主循环: 等帧包 → 帧录制 → 状态回传; 哨兵帧退出;
//   * resize 请求缓存(最新覆盖, 合并多次请求; 渲染线程帧首经
//     RenderService::recordFrame 消费并调 RhiSystem::onResize);
//   * lastFrameStatus 原子回传(渲染线程写, 游戏线程读)。
//
// 线程契约:
//   * submitFrame / enqueueResize / takeResizeRequest / lastFrameStatus
//     任意线程可调(互斥/原子保护);
//   * run() 在专用 std::thread 上执行, 经 Owner.recordFrame 完成一帧录制
//     (RenderService 私有, 本类是唯一调用者);
//   * RhiSystem 的全部帧接口(beginFrame / commandList / submitFrame /
//     onResize)只在本线程调用 —— 主线程不再触碰(除 initialize / shutdown
//     生命周期, 且保证在本线程启动前 / 停止后执行)。
//
// 命名遵循 docs/devnote.md。

#include <infra/common/Export.hpp>

#include <mirfak/core/FramePacket.hpp>
#include <mirfak/core/RenderService.hpp>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace pictor::mirfak {

class PICTOR_CORE_API RenderThread
{
public:
    /** @brief 帧包队列槽位数(三槽位轮转, v1 固定; 在途 ≤ 该值)。 */
    static constexpr uint64_t FramePacketSlots = 3;

    /** @brief 哨兵帧帧号(关闭路径投递; 与游戏帧号空间约定不冲突)。 */
    static constexpr uint64_t SentinelFrameNumber = ~0ull;

    explicit RenderThread(RenderService& Owner);
    ~RenderThread();

    RenderThread(RenderThread const&) = delete;
    RenderThread& operator=(RenderThread const&) = delete;

    /** @brief 启动渲染线程(幂等; 已运行时直接返回 true)。 */
    bool start();

    /**
     * @brief 投递哨兵帧并 join(幂等; 未启动直接返回)。丢弃尚未消费的帧包
     *        (关闭路径不再渲染)。
     */
    void stop() noexcept;

    /** @brief 渲染线程是否在运行。 */
    [[nodiscard]] bool isRunning() const noexcept;

    /**
     * @brief 游戏线程投递帧包。
     * @return true = 已入队; false = 队列满(丢帧)或线程未运行/关闭中
     */
    bool submitFrame(FramePacket Packet);

    /**
     * @brief 渲染线程已消费(完成录制)的帧包总数(评审 2026-12-22 FPS 计量:
     *        lastFrameStatus 为粘性状态, 游戏线程高频轮询会重复计数 —— 用
     *        单调递增的消费数做差分才是真实渲染帧率).
     */
    [[nodiscard]] uint64_t consumedFrames() const noexcept;

    /**
     * @brief 帧包环是否有空槽(评审 2026-12-22 实机优化): 供游戏线程在构建
     *        昂贵帧包(UI 列表深拷贝等)之前查询 —— 满环时跳过构建, 避免
     *        "构建 → submitFrame 被拒 → 本地帧包析构"路径上每帧 73KB 级
     *        列表经调试分配器隔离区销毁的 churn.
     */
    [[nodiscard]] bool hasCapacity() const noexcept;

    /** @brief 游戏线程投递 resize(最新覆盖; 渲染线程帧首消费)。 */
    void enqueueResize(uint32_t Width, uint32_t Height);

    /** @brief 渲染线程帧首取出待处理 resize(无则 nullopt)。 */
    [[nodiscard]] std::optional<std::pair<uint32_t, uint32_t>> takeResizeRequest();

    /** @brief 最近完成帧状态(渲染线程写, 游戏线程可读; 初始 Skipped)。 */
    [[nodiscard]] EFrameStatus lastFrameStatus() const noexcept;

private:
    /** @brief 渲染线程主循环(哨兵帧退出; 帧异常保活)。 */
    void run() noexcept;

    RenderService& Owner;

    std::thread Worker;
    mutable std::mutex Mutex;   // const 查询(hasCapacity)也需锁
    std::condition_variable Condition;

    std::array<FramePacket, FramePacketSlots> Packets;   // 三槽位轮转
    uint64_t WriteIndex{0};                              // 单调递增; 槽位 = % FramePacketSlots
    uint64_t ReadIndex{0};
    bool     Stopping{false};                            // 关闭中(拒收新帧包)

    bool     HasResize{false};                           // resize 请求(最新覆盖)
    uint32_t ResizeWidth{0};
    uint32_t ResizeHeight{0};

    std::atomic<EFrameStatus> LastStatus{EFrameStatus::Skipped};
};

} // namespace pictor::mirfak
