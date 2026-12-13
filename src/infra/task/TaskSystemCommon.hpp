#pragma once
// ============================================================================
// TaskSystemCommon.hpp — 任务系统对外配置与编译期常量
// ============================================================================
// 引擎侧按需修改本头文件(或经构建系统注入), 任务系统其余代码不出现散落常量.

#include <cstddef>
#include <cstdint>

#include <infra/task/WorkerPool.hpp>

namespace infra {

/**
 * @brief 可驱动命名线程槽数(数组按 ENamedThread::Render 起映射).
 * @note 修改本常量即可调整容量; 必须 >= ENamedThread::Count - 2(Render/Rhi/Audio).
 */
inline constexpr size_t TaskSystemNamedThreadSlots = 4;

/**
 * @brief Fiber 默认栈大小(字节; 16 的倍数, >= 4096).
 */
inline constexpr size_t TaskSystemFiberStackBytes = 64 * 1024;

/**
 * @brief Fiber 池默认容量(initialize 时分配).
 */
inline constexpr uint32_t TaskSystemFiberPoolSize = 256;

/**
 * @brief 命名线程空闲时的退避睡眠(微秒).
 */
inline constexpr uint32_t TaskSystemNamedThreadIdleSleepUs = 200;

/**
 * @brief 任务系统总配置(initialize 的一次性入参).
 */
struct TaskSystemConfig {
    WorkerPoolConfig Pool{};                             // 主池配置
    uint32_t         FiberPoolCount         = TaskSystemFiberPoolSize;
    uint32_t         NamedThreadIdleSleepUs = TaskSystemNamedThreadIdleSleepUs;
};

} // namespace infra
