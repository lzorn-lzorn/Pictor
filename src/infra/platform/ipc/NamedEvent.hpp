// NamedEvent.hpp — 命名唤醒事件: 跨进程的"有事发生"通知原语.
//
// 定位: 心跳 / 检查点 / 日志等高频跨进程唤醒(生产者 SetEvent, 消费者带超时
// 等待). 唤醒可合并且不要求计数 —— 语义近似自动重置事件:
//   * Win32: 命名自动重置事件(CreateEventW / OpenEventW / SetEvent /
//     WaitForSingleObject);
//   * Linux/Android: 命名信号量(sem_open / sem_post / sem_timedwait);
//   * Apple: 无 sem_timedwait, 句柄恒无效 —— 消费者退化为短睡眠轮询
//     (waitNamedEvent 睡眠 10ms 后按超时返回).
//
// 属 PlatformOs 叶子目标, 与 SharedFileMapping 同源: 引擎与 watchdog
// 独立进程共用同一实现.

#pragma once

#include <infra/platform/PlatformTypes.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace infra {

/**
 * @brief 命名事件句柄(值语义, 可移动不可复制).
 */
struct NamedEvent {
    uint64_t    Handle{0};   ///< Win32 HANDLE / POSIX sem_t*; 0 = 无效(轮询退化)
    std::string Name;        ///< 双进程约定的名字(诊断用)

    NamedEvent() = default;

    NamedEvent(uint64_t InHandle, std::string InName) : Handle(InHandle), Name(std::move(InName)) {}

    NamedEvent(NamedEvent const&) = delete;
    NamedEvent& operator=(NamedEvent const&) = delete;

    NamedEvent(NamedEvent&& Other) noexcept {
        *this = std::move(Other);
    }

    NamedEvent& operator=(NamedEvent&& Other) noexcept {
        if (this != &Other) {
            Handle = Other.Handle;
            Name = std::move(Other.Name);
            Other.Handle = 0;
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return Handle != 0; }
};

/**
 * @brief 创建命名事件(生产者侧; 已存在同名事件时失败, 由调用方决定接管策略).
 * @param Name 事件名(平台命名规则内部处理, 如 POSIX 前导 '/')
 * @param OutError 失败时写入结构化错误
 * @return 事件句柄; 失败返回 nullopt
 */
[[nodiscard]] std::optional<NamedEvent> createNamedEvent(std::string const& Name,
                                                         PlatformError& OutError);

/**
 * @brief 打开已存在的命名事件(消费者侧).
 * @param Name 事件名
 * @param OutError 失败时写入结构化错误
 * @return 事件句柄; 失败返回 nullopt
 */
[[nodiscard]] std::optional<NamedEvent> openNamedEvent(std::string const& Name,
                                                       PlatformError& OutError);

/**
 * @brief 唤醒所有等待者(无等待者时信号合并且丢失 —— 自动重置语义).
 */
void signalNamedEvent(NamedEvent const& Event) noexcept;

/**
 * @brief 等待事件被唤醒.
 * @param Event 事件句柄; 无效句柄退化为 10ms 短睡眠(Apple 轮询)
 * @param TimeoutMs 等待上限(毫秒)
 * @return true = 被唤醒; false = 超时(或句柄无效)
 */
[[nodiscard]] bool waitNamedEvent(NamedEvent const& Event, uint32_t TimeoutMs) noexcept;

/**
 * @brief 关闭事件句柄(幂等).
 */
void closeNamedEvent(NamedEvent& Event) noexcept;

} // namespace infra
