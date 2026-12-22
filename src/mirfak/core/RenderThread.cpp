// ============================================================================
// RenderThread.cpp — RenderService 专用渲染线程实现
// ============================================================================
//
// 主循环(run, 渲染线程):
//   1. 条件变量等待新帧包(哨兵帧触发退出);
//   2. 帧包按序消费(Front 槽位 move 出队, 空出槽位供游戏线程写入);
//   3. Owner.recordFrame: resize 消费 → 预检 → drainCommands / applyPending
//      / 设置比对 → RhiSystem::beginFrame → 录制 → submitFrame(全流程详见
//      RenderService.cpp 文件头注释);
//   4. lastFrameStatus 原子回传; 帧异常外层兜底保活(线程不退出)。
//
// 队列语义: WriteIndex / ReadIndex 单调递增, 槽位取模。在途 = Write -
// Read; 满(FramePacketSlots)时 submitFrame 返回 false(丢帧, 不阻塞主
// 线程 —— 事件泵与 watchdog 心跳全在主线程, 不受渲染线程影响)。哨兵帧
// 绕过容量检查直接入队(此时队列已被清空, 只会有一个哨兵在队)。
//
// 命名遵循 docs/devnote.md。

#include <mirfak/core/RenderThread.hpp>

#include <infra/logger/Logger.hpp>

#include <exception>
#include <utility>

namespace pictor::mirfak {

DECLARE_LOG_CATEGORY(LogRenderThread, "#7E57C2");

RenderThread::RenderThread(RenderService& Owner)
    : Owner(Owner)
{
}

RenderThread::~RenderThread()
{
    stop();
}

bool RenderThread::start()
{
    std::lock_guard Lock(Mutex);
    if (Worker.joinable()) {
        return true;   // 已运行(幂等)
    }
    Stopping = false;
    WriteIndex = ReadIndex = 0;
    Packets.fill(FramePacket{});
    try {
        Worker = std::thread(&RenderThread::run, this);
    } catch (std::exception const& E) {
        LOG_ERROR(LogRenderThread, "渲染线程启动失败: {}", E.what());
        return false;
    }
    return true;
}

void RenderThread::stop() noexcept
{
    {
        std::lock_guard Lock(Mutex);
        if (!Worker.joinable()) {
            // 未启动(或已停止): 复位队列状态后返回(幂等)。
            Stopping = false;
            WriteIndex = ReadIndex = 0;
            Packets.fill(FramePacket{});
            return;
        }
        // 丢弃尚未消费的帧包(关闭路径不再渲染), 只投递哨兵帧。
        Packets.fill(FramePacket{});
        WriteIndex = 0;
        ReadIndex = 0;
        FramePacket Sentry;
        Sentry.FrameNumber = SentinelFrameNumber;
        Packets[0] = std::move(Sentry);
        WriteIndex = 1;
        Stopping = true;
    }
    Condition.notify_all();
    Worker.join();
    // 线程已退出; 复位状态(允许 start 重启)。
    std::lock_guard Lock(Mutex);
    Stopping = false;
    WriteIndex = ReadIndex = 0;
    Packets.fill(FramePacket{});
}

bool RenderThread::isRunning() const noexcept
{
    // joinable 只在本类内变更(start/stop 均为主线程顺序调用), 跨线程读取安全。
    return Worker.joinable();
}

bool RenderThread::submitFrame(FramePacket Packet)
{
    std::lock_guard Lock(Mutex);
    if (!Worker.joinable() || Stopping) {
        return false;   // 未运行/关闭中
    }
    if (WriteIndex - ReadIndex >= FramePacketSlots) {
        return false;   // 三槽全部在途 → 丢帧(不阻塞主线程, 不打日志刷屏)
    }
    Packets[static_cast<size_t>(WriteIndex % FramePacketSlots)] = std::move(Packet);
    ++WriteIndex;
    Condition.notify_one();
    return true;
}

bool RenderThread::hasCapacity() const noexcept
{
    std::lock_guard Lock(Mutex);
    return Worker.joinable() && !Stopping &&
           WriteIndex - ReadIndex < FramePacketSlots;
}

uint64_t RenderThread::consumedFrames() const noexcept
{
    std::lock_guard Lock(Mutex);
    return ReadIndex;
}

void RenderThread::enqueueResize(uint32_t Width, uint32_t Height)
{
    if (Width == 0 || Height == 0) {
        return;
    }
    std::lock_guard Lock(Mutex);
    // 最新覆盖: 多次 resize 合并为一次重建(与帧包顺序无关)。
    HasResize = true;
    ResizeWidth = Width;
    ResizeHeight = Height;
}

std::optional<std::pair<uint32_t, uint32_t>> RenderThread::takeResizeRequest()
{
    std::lock_guard Lock(Mutex);
    if (!HasResize) {
        return std::nullopt;
    }
    HasResize = false;
    return std::make_pair(ResizeWidth, ResizeHeight);
}

EFrameStatus RenderThread::lastFrameStatus() const noexcept
{
    return LastStatus.load(std::memory_order_relaxed);
}

void RenderThread::run() noexcept
{
    for (;;) {
        FramePacket Packet;
        {
            std::unique_lock Lock(Mutex);
            Condition.wait(Lock, [&] {
                return Stopping || ReadIndex < WriteIndex;
            });
            if (ReadIndex >= WriteIndex) {
                break;   // 停止且队列已空(防御; 正常路径经哨兵帧退出)
            }
            Packet = std::move(Packets[static_cast<size_t>(ReadIndex % FramePacketSlots)]);
            Packets[static_cast<size_t>(ReadIndex % FramePacketSlots)] = FramePacket{};
            ++ReadIndex;
        }
        Condition.notify_one();   // 空出槽位(游戏线程侧丢帧策略, 无需等待写)

        if (Packet.FrameNumber == SentinelFrameNumber) {
            break;   // 哨兵帧: 退出循环(已 join 前由 stop 保证 join 返回)
        }

        // 一帧录制(RhiSystem 全流程在 Owner.recordFrame)。渲染线程异常保活:
        // 录制函数内部已保持"槽位必提交"不变量, 此处外层兜底保证线程不退出。
        EFrameStatus Status = EFrameStatus::Skipped;
        try {
            Status = Owner.recordFrame(std::move(Packet));
        } catch (std::exception const& E) {
            LOG_ERROR(LogRenderThread, "渲染线程帧异常(帧 {}): {}", Packet.FrameNumber, E.what());
        } catch (...) {
            LOG_ERROR(LogRenderThread, "渲染线程帧未知异常(帧 {})", Packet.FrameNumber);
        }
        LastStatus.store(Status, std::memory_order_relaxed);
    }
}

} // namespace pictor::mirfak
