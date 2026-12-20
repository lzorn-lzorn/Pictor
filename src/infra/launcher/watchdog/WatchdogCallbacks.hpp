// WatchdogCallbacks.hpp — watchdog 进程内回调注册表(头文件实现).
//
// 回调在监控线程(watchdog 主线程)按注册序执行 —— 游戏线程死亡后回调依然能
// 执行, 这是回调放在 watchdog 侧的根本原因. 单个回调异常被吞掉并计数(经
// ErrorSink 报告), 绝不拖垮监控循环; dispatch 先取快照后执行, 回调内可
// 安全地 add / remove.

#pragma once

#include <infra/launcher/watchdog/WatchdogProtocol.hpp>

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pictor::watchdog {

class WatchdogCallbacks {
public:
    using Callback  = std::function<void(WatchdogEvent const&)>;
    using ErrorSink = std::function<void(std::string_view)>;

    /**
     * @brief 注册某局面的回调.
     * @param Situation 目标局面
     * @param Cb 回调
     * @return token(供 remove)
     */
    uint64_t add(ESituation Situation, Callback Cb) {
        Entry NewEntry;
        NewEntry.Token = NextToken++;
        NewEntry.Situation = Situation;
        NewEntry.Cb = std::move(Cb);
        std::lock_guard Lock(Mutex);
        Entries.push_back(std::move(NewEntry));
        return Entries.back().Token;
    }

    /**
     * @brief 注册特定检查点节点的回调.
     * @param NodeId 节点号
     * @param Cb 回调
     * @return token(供 remove)
     */
    uint64_t addCheckpoint(uint32_t NodeId, Callback Cb) {
        Entry NewEntry;
        NewEntry.Token = NextToken++;
        NewEntry.Situation = ESituation::CheckpointReached;
        NewEntry.NodeId = NodeId;
        NewEntry.Cb = std::move(Cb);
        std::lock_guard Lock(Mutex);
        Entries.push_back(std::move(NewEntry));
        return Entries.back().Token;
    }

    /**
     * @brief 注册全局面回调(任意事件).
     * @param Cb 回调
     * @return token(供 remove)
     */
    uint64_t addAny(Callback Cb) {
        Entry NewEntry;
        NewEntry.Token = NextToken++;
        NewEntry.Cb = std::move(Cb);
        std::lock_guard Lock(Mutex);
        Entries.push_back(std::move(NewEntry));
        return Entries.back().Token;
    }

    /**
     * @brief 反注册.
     * @param Token add 返回的 token
     * @return 是否找到并移除
     */
    bool remove(uint64_t Token) noexcept {
        std::lock_guard Lock(Mutex);
        for (size_t Index = 0; Index < Entries.size(); ++Index) {
            if (Entries[Index].Token == Token) {
                Entries.erase(Entries.begin() + static_cast<ptrdiff_t>(Index));
                return true;
            }
        }
        return false;
    }

    /**
     * @brief 分发事件到全部匹配回调(按注册序; 单个回调异常吞掉并计数).
     */
    void dispatch(WatchdogEvent const& Event) noexcept {
        std::vector<Callback> Snapshot;
        {
            std::lock_guard Lock(Mutex);
            Snapshot.reserve(Entries.size());
            for (Entry const& EntryValue : Entries) {
                if (matches(EntryValue, Event)) {
                    Snapshot.push_back(EntryValue.Cb);
                }
            }
        }
        for (Callback const& Cb : Snapshot) {
            try {
                Cb(Event);
            } catch (std::exception const& Ex) {
                reportError(std::string("回调异常: ") + Ex.what());
            } catch (...) {
                reportError("回调未知异常");
            }
        }
    }

    /**
     * @brief 设置回调异常的报告出口(通常接共享日志).
     */
    void setErrorSink(ErrorSink Sink) {
        std::lock_guard Lock(Mutex);
        ErrorSinkValue = std::move(Sink);
    }

    [[nodiscard]] uint64_t errorCount() const noexcept { return ErrorCount; }

    [[nodiscard]] size_t count() const noexcept {
        std::lock_guard Lock(Mutex);
        return Entries.size();
    }

private:
    struct Entry {
        uint64_t                  Token{0};
        std::optional<ESituation> Situation;   ///< 空 = 任意局面(除非 NodeId 限定)
        std::optional<uint32_t>   NodeId;      ///< 限定检查点节点
        Callback                  Cb;
    };

    static bool matches(Entry const& EntryValue, WatchdogEvent const& Event) noexcept {
        if (EntryValue.NodeId) {
            return Event.Situation == ESituation::CheckpointReached &&
                   Event.NodeId == *EntryValue.NodeId;
        }
        if (EntryValue.Situation) {
            return Event.Situation == *EntryValue.Situation;
        }
        return true;
    }

    void reportError(std::string Message) noexcept {
        ++ErrorCount;
        ErrorSink Sink;
        {
            std::lock_guard Lock(Mutex);
            Sink = ErrorSinkValue;
        }
        if (Sink) {
            try {
                Sink(Message);
            } catch (...) {
            }
        }
    }

    // —— 成员 ——
    mutable std::mutex Mutex;
    uint64_t           NextToken{1};
    std::vector<Entry> Entries;
    ErrorSink          ErrorSinkValue;
    uint64_t           ErrorCount{0};
};

} // namespace pictor::watchdog
