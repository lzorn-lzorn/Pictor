// IpcLayout.hpp — watchdog IPC 文件的共享内存布局(主进程与 watchdog 进程
// 编译同一份头文件, 布局由 static_assert 锁死)
//
// 区域结构(RegionByteSize ≈ 36 KiB):
//   IpcHeader{魔数/协议版本/游戏身份与状态; 心跳单元; 看门单元; 共享日志锁;
//             检查点环控制; 命令环控制}
//   CheckpointSlot[1024] + CommandSlot[64]
//
// 环协议(每个环恰好一个写线程, 读者在另一进程):
//   * 写者: 先写负载字段, 最后 Sequence.store(release) 作为发布标记;
//   * 读者: 先读 Sequence(acquire) 非零再拷负载, 复读 Sequence 验证槽位
//     未被覆盖(drop-oldest 策略下写者可能正改写该槽), 不一致则丢弃;
//   * 溢出策略 drop-oldest: 写者推进读索引, 最旧记录被覆盖并计数 ——
//     崩溃瞬间最新的检查点/命令仍在环里, 由 watchdog 收尾落盘.
//
// 共享日志锁(LogLockCell, 游戏进程绝对优先 —— 用户需求: 两进程写同一
// 文件发生冲突时游戏优先, watchdog 的日志永远可以晚一点):
//   * 游戏写: 先置 GamePending(宣告意图)→ CAS 获取 → 单行写出 → 释放;
//     至多等待 watchdog 一个批次; 超时(50ms)强抢 —— 游戏永远优先;
//   * watchdog 写: 游戏有意图 / 持锁 / 刚写完(宽限期内)一律让行并缓冲;
//     仅在空闲窗口写单批(锁内绝不 fsync); 缓冲滞留超 ForceAfter 或超容量
//     上限才破例抢一次批(游戏至多等一个批次).
//
// std::atomic 驻留映射内存的前提: 同主机双进程、同工具链、无锁原子(x64
// 32/64 位原子均无锁), 与 <infra/platform/ipc/SharedFileMapping.hpp> 配合.

#pragma once

#include <infra/platform/time/Time.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

namespace pictor::watchdog::ipc {

inline constexpr char     MagicBytes[8]    = {'P', 'W', 'D', 'G', 'I', 'P', 'C', '2'};
inline constexpr uint32_t CurrentProtocolVersion = 2;

inline constexpr uint32_t CheckpointRingCapacity = 1024;   // 必须 2^n(索引取模)
inline constexpr uint32_t CommandRingCapacity    = 64;

// —— 槽位(Sequence 原子为发布标记; 负载为普通字段, 读者按撕裂校验消费) ——

struct alignas(8) CheckpointSlot {
    std::atomic<uint64_t> Sequence{0};
    uint64_t              TimestampUs{0};
    uint32_t              NodeId{0};
    uint32_t              Payload{0};
    uint64_t              Reserved{0};
};
static_assert(sizeof(CheckpointSlot) == 32);

struct alignas(8) CommandSlot {
    std::atomic<uint64_t> Sequence{0};
    uint32_t              Command{0};
    uint32_t              Argument0{0};
    uint32_t              Argument1{0};
    uint64_t              Reserved{0};
};
static_assert(sizeof(CommandSlot) == 32);

// —— SPSC 环控制头 ——
struct alignas(64) RingControl {
    std::atomic<uint64_t> WriteIndex{0};     // 写者独占推进
    std::atomic<uint64_t> ReadIndex{0};      // 读者推进; drop-oldest 时写者亦推进
    std::atomic<uint64_t> DroppedCount{0};   // 覆盖丢弃累计
};

// —— 心跳单元(游戏线程每帧写) ——
struct alignas(64) HeartbeatCell {
    std::atomic<uint64_t> Sequence{0};       // 每帧 +1(发布标记)
    std::atomic<uint64_t> TimestampUs{0};    // 最近心跳(单调微秒)
    std::atomic<uint64_t> EchoedEpoch{0};    // 回显的 watchdog 轮次(往返回应)
    std::atomic<uint64_t> Reserved{0};
};

// —— 看门单元(watchdog 每轮写) ——
struct alignas(64) WatchdogCell {
    std::atomic<uint64_t> Epoch{0};          // watchdog 每轮 +1
    std::atomic<uint64_t> LastCheckUs{0};    // watchdog 最近一轮检查时刻
    std::atomic<uint32_t> WatchdogPid{0};
    std::atomic<uint32_t> WatchdogState{0};  // EWatchdogState
};

// —— 共享日志锁(游戏优先) ——

enum class ELogLockOwner : uint32_t {
    Free     = 0,
    Game     = 1,
    Watchdog = 2,
};

/// 游戏等待锁的上限: 超时强抢(游戏永远优先, watchdog 卡死也不阻塞游戏).
inline constexpr uint64_t GameLockForceReclaimMicroseconds = 50000;

/// watchdog 让行宽限: 游戏刚写完该时长内 watchdog 不抢写(避免打扰繁忙的游戏).
inline constexpr uint64_t WatchdogLogIdleGraceMicroseconds = 50000;

struct alignas(64) LogLockCell {
    std::atomic<uint32_t> Owner{0};                  // ELogLockOwner
    std::atomic<uint32_t> GamePending{0};            // 游戏宣告写意图(优先指示)
    std::atomic<uint64_t> GameWriteCount{0};         // 游戏累计写行数
    std::atomic<uint64_t> GameLastWriteUs{0};        // 游戏最近一次写完成时刻
    std::atomic<uint64_t> GameForceReclaims{0};      // 游戏强抢次数(watchdog 卡死诊断)
    std::atomic<uint64_t> WatchdogWriteCount{0};     // watchdog 累计批次/行数
    std::atomic<uint64_t> WatchdogDeferredCount{0};  // watchdog 让行次数
};

/**
 * @brief 游戏侧获取日志锁(优先级最高): 宣告意图 → CAS 获取 → 超时强抢.
 * @note 正常路径至多等待 watchdog 一个批次(微秒级); 强抢仅发生在 watchdog
 *       异常持锁时, 计数 GameForceReclaims 供诊断.
 */
inline void acquireLogLockForGame(LogLockCell& Cell) noexcept {
    Cell.GamePending.store(1, std::memory_order_release);
    uint64_t const Deadline =
        infra::getMonotonicMicroseconds() + GameLockForceReclaimMicroseconds;
    for (;;) {
        uint32_t Expected = static_cast<uint32_t>(ELogLockOwner::Free);
        if (Cell.Owner.compare_exchange_strong(Expected, static_cast<uint32_t>(ELogLockOwner::Game),
                                               std::memory_order_acq_rel)) {
            return;
        }
        if (infra::getMonotonicMicroseconds() >= Deadline) {
            Cell.Owner.store(static_cast<uint32_t>(ELogLockOwner::Game),
                             std::memory_order_release);
            Cell.GameForceReclaims.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        std::this_thread::yield();
    }
}

/**
 * @brief 游戏侧释放日志锁(更新统计后先释放 Owner 再清意图).
 */
inline void releaseLogLockForGame(LogLockCell& Cell) noexcept {
    Cell.GameWriteCount.fetch_add(1, std::memory_order_relaxed);
    Cell.GameLastWriteUs.store(infra::getMonotonicMicroseconds(), std::memory_order_relaxed);
    Cell.Owner.store(static_cast<uint32_t>(ELogLockOwner::Free), std::memory_order_release);
    Cell.GamePending.store(0, std::memory_order_release);
}

/**
 * @brief watchdog 侧尝试获取日志锁(空闲窗口内): 游戏有意图 / 持锁 / 刚写完
 *       一律让行.
 * @param IdleGraceUs 游戏最近写完后的宽限时长(微秒)
 * @return true = 已持有(必须尽快写单批并 release, 锁内禁止 fsync)
 * @note 上一 watchdog 实例死时残留的 Owner==Watchdog 在此复位接管.
 */
inline bool tryAcquireLogLockForWatchdog(LogLockCell& Cell, uint64_t IdleGraceUs) noexcept {
    if (Cell.GamePending.load(std::memory_order_acquire) != 0) {
        return false;   // 游戏即将写: 让行
    }
    uint32_t const Owner = Cell.Owner.load(std::memory_order_acquire);
    if (Owner == static_cast<uint32_t>(ELogLockOwner::Game)) {
        return false;   // 游戏正在写: 让行
    }
    if (Owner == static_cast<uint32_t>(ELogLockOwner::Watchdog)) {
        // 本进程从不跨调用持锁 → 该值必为上一实例残留: 复位接管
        Cell.Owner.store(static_cast<uint32_t>(ELogLockOwner::Free), std::memory_order_release);
    }
    uint64_t const LastWrite = Cell.GameLastWriteUs.load(std::memory_order_acquire);
    if (LastWrite != 0 && infra::getMonotonicMicroseconds() - LastWrite < IdleGraceUs) {
        return false;   // 游戏刚写完: 等宽限期, 避免打扰
    }
    uint32_t Expected = static_cast<uint32_t>(ELogLockOwner::Free);
    return Cell.Owner.compare_exchange_strong(Expected,
                                              static_cast<uint32_t>(ELogLockOwner::Watchdog),
                                              std::memory_order_acq_rel);
}

/**
 * @brief watchdog 强制尝试获取日志锁(逃生舱): 忽略意图与宽限期, 但不抢游戏
 *       已持有的锁.
 */
inline bool tryForceAcquireLogLockForWatchdog(LogLockCell& Cell) noexcept {
    uint32_t Expected = static_cast<uint32_t>(ELogLockOwner::Free);
    return Cell.Owner.compare_exchange_strong(Expected,
                                              static_cast<uint32_t>(ELogLockOwner::Watchdog),
                                              std::memory_order_acq_rel);
}

/**
 * @brief watchdog 侧释放日志锁.
 */
inline void releaseLogLockForWatchdog(LogLockCell& Cell) noexcept {
    Cell.WatchdogWriteCount.fetch_add(1, std::memory_order_relaxed);
    Cell.Owner.store(static_cast<uint32_t>(ELogLockOwner::Free), std::memory_order_release);
}

/**
 * @brief 游戏死亡后的接管复位(无竞争场景): 清理游戏残留的持锁/意图.
 */
inline void resetLogLockAfterGameDeath(LogLockCell& Cell) noexcept {
    Cell.Owner.store(static_cast<uint32_t>(ELogLockOwner::Free), std::memory_order_release);
    Cell.GamePending.store(0, std::memory_order_release);
}

// —— 头部/总控 ——

struct alignas(64) IpcHeader {
    char                  Magic[8]{};        // 非原子: 仅接管/重建时写
    std::atomic<uint32_t> ProtocolVersion{CurrentProtocolVersion};
    std::atomic<uint32_t> GamePid{0};
    std::atomic<uint32_t> GameThreadId{0};
    std::atomic<uint32_t> GameState{0};      // EGameState
    std::atomic<uint32_t> GameBootId{0};     // 接管/重建时 +1(watchdog 检测换代)
    HeartbeatCell         Heartbeat;
    WatchdogCell          Watchdog;
    LogLockCell           LogLock;
    RingControl           CheckpointRing;
    RingControl           CommandRing;
};

// —— 整个映射区域(placement-new 到映射内存) ——

struct alignas(4096) IpcRegion {
    IpcHeader      Header;
    CheckpointSlot CheckpointSlots[CheckpointRingCapacity];
    CommandSlot    CommandSlots[CommandRingCapacity];
};
inline constexpr size_t RegionByteSize = sizeof(IpcRegion);

// —— 写者原语 ——

inline void pushCheckpoint(RingControl& Control, CheckpointSlot* Slots, uint64_t Sequence,
                           uint64_t TimestampUs, uint32_t NodeId, uint32_t Payload) noexcept {
    uint64_t const Write = Control.WriteIndex.load(std::memory_order_relaxed);
    uint64_t const Read  = Control.ReadIndex.load(std::memory_order_acquire);
    if (Write - Read >= CheckpointRingCapacity) {
        Control.ReadIndex.store(Write - CheckpointRingCapacity + 1, std::memory_order_release);
        Control.DroppedCount.fetch_add(1, std::memory_order_relaxed);
    }
    CheckpointSlot& Slot = Slots[Write % CheckpointRingCapacity];
    Slot.TimestampUs = TimestampUs;
    Slot.NodeId      = NodeId;
    Slot.Payload     = Payload;
    Slot.Sequence.store(Sequence, std::memory_order_release);   // 发布
    Control.WriteIndex.store(Write + 1, std::memory_order_release);
}

inline void pushCommand(RingControl& Control, CommandSlot* Slots, uint64_t Sequence,
                        uint32_t Command, uint32_t Argument0, uint32_t Argument1) noexcept {
    uint64_t const Write = Control.WriteIndex.load(std::memory_order_relaxed);
    uint64_t const Read  = Control.ReadIndex.load(std::memory_order_acquire);
    if (Write - Read >= CommandRingCapacity) {
        Control.ReadIndex.store(Write - CommandRingCapacity + 1, std::memory_order_release);
        Control.DroppedCount.fetch_add(1, std::memory_order_relaxed);
    }
    CommandSlot& Slot = Slots[Write % CommandRingCapacity];
    Slot.Command   = Command;
    Slot.Argument0 = Argument0;
    Slot.Argument1 = Argument1;
    Slot.Sequence.store(Sequence, std::memory_order_release);
    Control.WriteIndex.store(Write + 1, std::memory_order_release);
}

// —— 读者原语(返回 false = 无新记录, 或该条撕裂/被丢弃; 成功时 Out 有效) ——

struct CheckpointRecord {
    uint64_t Sequence{0};
    uint64_t TimestampUs{0};
    uint32_t NodeId{0};
    uint32_t Payload{0};
};

inline bool tryPopCheckpoint(RingControl& Control, CheckpointSlot const* Slots,
                             CheckpointRecord& Out) {
    uint64_t const Write = Control.WriteIndex.load(std::memory_order_acquire);
    uint64_t const Read  = Control.ReadIndex.load(std::memory_order_relaxed);
    if (Read >= Write) {
        return false;
    }
    CheckpointSlot const& Slot = Slots[Read % CheckpointRingCapacity];
    uint64_t const Seq = Slot.Sequence.load(std::memory_order_acquire);
    if (Seq == 0) {
        return false;   // 槽位尚未发布
    }
    Out.Sequence    = Seq;
    Out.TimestampUs = Slot.TimestampUs;
    Out.NodeId      = Slot.NodeId;
    Out.Payload     = Slot.Payload;
    if (Slot.Sequence.load(std::memory_order_acquire) != Seq) {
        return false;   // 被覆盖(撕裂), 丢弃
    }
    uint64_t Expected = Read;
    if (!Control.ReadIndex.compare_exchange_strong(Expected, Read + 1,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_relaxed)) {
        return false;   // 写者已推进(该条被 drop-oldest)
    }
    return true;
}

struct CommandRecord {
    uint64_t Sequence{0};
    uint32_t Command{0};
    uint32_t Argument0{0};
    uint32_t Argument1{0};
};

inline bool tryPopCommand(RingControl& Control, CommandSlot const* Slots, CommandRecord& Out) {
    uint64_t const Write = Control.WriteIndex.load(std::memory_order_acquire);
    uint64_t const Read  = Control.ReadIndex.load(std::memory_order_relaxed);
    if (Read >= Write) {
        return false;
    }
    CommandSlot const& Slot = Slots[Read % CommandRingCapacity];
    uint64_t const Seq = Slot.Sequence.load(std::memory_order_acquire);
    if (Seq == 0) {
        return false;
    }
    Out.Sequence  = Seq;
    Out.Command   = Slot.Command;
    Out.Argument0 = Slot.Argument0;
    Out.Argument1 = Slot.Argument1;
    if (Slot.Sequence.load(std::memory_order_acquire) != Seq) {
        return false;
    }
    uint64_t Expected = Read;
    if (!Control.ReadIndex.compare_exchange_strong(Expected, Read + 1,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_relaxed)) {
        return false;
    }
    return true;
}

} // namespace pictor::watchdog::ipc
