#pragma once

#include <infra/platform/PlatformEvent.hpp>

#include <cstdint>
#include <span>

namespace infra {

// ============================ 泵策略 =======================================

/**
 * @brief 消息泵策略(决定 pump 的阻塞行为).
 */
enum class EPumpPolicy : uint8_t {
    Poll,        ///< 排空现有事件后立即返回(帧循环常态)
    Wait,        ///< 阻塞至至少一个事件到达(后台省电)
    WaitTimeout, ///< 阻塞至事件到达或超时(超时见 setWaitTimeout)
};

/**
 * @brief 事件流统计(Posted/Dropped 为原子计数, 任意线程安全).
 */
struct EventSourceStats {
    uint64_t Posted{0};   ///< 成功入队事件数
    uint64_t Dropped{0};  ///< 队列满丢弃事件数
    uint64_t Drained{0};  ///< 累计输出事件数(含被过滤的)
};

// ============================ 接口 =========================================

/**
 * @brief 事件源: 泵 + 统一事件队列.
 * @note 线程契约: pump / drain 须在主线程; post 任意线程可调用.
 */
class IEventSource {
public:
    virtual ~IEventSource() = default;

    /**
     * @brief 驱动一轮消息泵: 先让后端处理原生事件(桌面), 再对账显示器状态.
     * @param Policy 阻塞策略
     * @note Wait/WaitTimeout 至少带回一个事件后返回; 移动端为排空操作.
     */
    virtual void pump(EPumpPolicy Policy) noexcept = 0;

    /**
     * @brief 设置 WaitTimeout 策略的超时.
     * @param Microseconds 超时(微秒); 0 表示永不超时(等同 Wait)
     */
    virtual void setWaitTimeout(uint64_t Microseconds) noexcept = 0;

    /**
     * @brief 取出本帧全部事件(按优先级带有序, 带内 FIFO).
     * @return 本帧事件视图; 在下次 drain 前有效, 留存须拷贝.
     * @note 事件过滤掩码(见 setEventFilter)在 drain 时生效.
     */
    [[nodiscard]] virtual std::span<PlatformEvent const> drain() noexcept = 0;

    /**
     * @brief 投递合成事件(任意线程): 模拟输入、测试注入、跨模块通知.
     * @param Event 事件(Stamp/Seq 由队列填充)
     * @return 入队成功返回 true; 队列满丢弃返回 false.
     */
    [[nodiscard]] virtual bool post(PlatformEvent Event) noexcept = 0;

    /**
     * @brief 设置事件过滤掩码(每 bit 对应一个 EEventType, 0 = 过滤掉).
     * @param Mask 掩码; EventFilterAll = 不过滤
     */
    virtual void setEventFilter(uint64_t Mask) noexcept = 0;

    /// @brief 当前过滤掩码.
    [[nodiscard]] virtual uint64_t getEventFilter() const noexcept = 0;

    /// @brief 事件流统计快照.
    [[nodiscard]] virtual EventSourceStats getStats() const noexcept = 0;

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& lastError() const noexcept = 0;
};

} // namespace infra
