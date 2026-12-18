// Time.hpp — 平台时间原语: 单调/墙上时钟、精确睡眠、性能计数.
//
// 定位: 平台层只提供"时间基准 + 睡眠原语 + 性能计数"三类纯函数; tick 结构、
// 游戏计时器与时间缩放属于引擎层. 全部函数为编译期绑定的无状态函数,
// 任意线程可调用(高频路径, 零虚派发).
//
// 命名(devnote): 取值函数 get- 前缀(O(1) 获取语义); 执行函数(返回 void)
// do- 前缀.
//
// 单位约定: 一律 uint64_t 微秒, 与 PlatformEvent.Stamp 同单位 —— 事件
// 时间戳与 deadline 可直接比较, 零换算. uint64 微秒可表示约 58 万年.
//
// std 覆盖度(为何存在本模块):
//   * 单调/墙上时钟: std::chrono 可覆盖, 兜底实现即 std;
//   * doSleepUntil: std 语义完备, 但 Windows Sleep 默认 15.6ms 粒度会毁掉
//     帧节奏 —— 原生实现用高精度 waitable timer 规避(且不产生
//     timeBeginPeriod 的全局副作用);
//   * getThreadCpuMicroseconds / getCpuCycles: std 无等价物, 必须平台原语.
//
// 语义约定:
//   * getMonotonicMicroseconds: 挂起期间可能停走(Windows/macOS 停, Linux
//     通常走); 平台不做 clamp —— "睡眠 8 小时"与"离线渲染真过了 8 小时"
//     平台无法区分, 引擎应在 AppResumed 后自行 clamp Delta(上限 0.25s);
//   * doSleepUntil: 纯阻塞睡眠, 绝对 deadline 语义; 提前唤醒(spurious/信号)
//     重算剩余继续睡; deadline 已过立即返回; 不做"睡过头修正";
//     与 EventSource::pump(Wait) 分工: 本函数是"必须睡满", 后者是"睡到有事";
//   * getCpuCycles: 高精度单调计数, 单位不承诺, 仅用于两次调用之差的相对
//     比较, 禁止跨线程比较或持久化; 平台无 cycle counter 时兜底为单调微秒.

#pragma once

#include <cstdint>

namespace infra {

/**
 * @brief 获取单调时钟微秒: 游戏时间的唯一来源(帧 Delta / 事件时间戳 / 超时计算).
 * @return 单调递增的微秒计数(与 PlatformEvent.Stamp 同单位, 可直接比较)
 * @note 不受用户改系统时间 / NTP 对时影响; 挂起期间可能停走, 见文件头约定.
 */
[[nodiscard]] uint64_t getMonotonicMicroseconds() noexcept;

/**
 * @brief 获取墙上时钟微秒(epoch 起): 存档时间戳 / 日志 / 对表.
 * @return 1970-01-01 起的微秒计数
 * @note 可被用户改时间 / NTP 影响; 永不参与 Delta 计算.
 */
[[nodiscard]] uint64_t getWallClockMicroseconds() noexcept;

/**
 * @brief 睡到单调时钟 deadline(微秒).
 * @param DeadlineMicroseconds 单调微秒绝对截止点
 * @note 提前唤醒重算剩余继续睡; deadline 已过立即返回; 纯阻塞, 不可被
 *       事件唤醒(事件等待请用 IEventSource::pump(Wait)).
 */
void doSleepUntil(uint64_t DeadlineMicroseconds) noexcept;

/**
 * @brief 睡眠指定微秒数(便捷版, 内部转 deadline 语义).
 * @param Microseconds 睡眠时长(微秒)
 * @note 绝对 deadline 消除多段睡眠的累积漂移.
 */
void doSleepFor(uint64_t Microseconds) noexcept;

/**
 * @brief 获取当前线程累计 CPU 时间(微秒): profiler 区分"在跑"与"在等".
 * @return 用户态 + 内核态 CPU 时间; 平台不支持时兜底为进程级 CPU 时间(粗).
 * @note 墙钟耗时 - CPU 时间 = 阻塞等待占比(等 vsync/fence/IO 的诊断线索).
 */
[[nodiscard]] uint64_t getThreadCpuMicroseconds() noexcept;

/**
 * @brief 获取高精度单调计数: 微基准与热点计时.
 * @return 单调递增计数(单位不承诺: 可能为 cycle tick 或纳秒)
 * @note 只做两次调用之差的相对比较; 平台无 cycle counter 时兜底为单调微秒.
 */
[[nodiscard]] uint64_t getCpuCycles() noexcept;

} // namespace infra
