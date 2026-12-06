//
// Created by Administrator on 2026/12/6.
//

#ifndef PICTOR_ENGINESUBSYSTEM_HPP
#define PICTOR_ENGINESUBSYSTEM_HPP

#include <runtime/engine/Engine.hpp>
#include <runtime/platform/PlatformContext.hpp>
#include <infra/containers/FlatHashTable.hpp>

#include <span>
#include <string_view>
#include <optional>

namespace pictor::runtime{
enum class Readiness : uint8_t {
    Registered   = 0,  // 对象已注册，什么都没做
    CoreReady    = 1,  // 核心可用：能提供基础服务
    Interactive  = 2,  // 可交互：主要能力开放
    FullyReady   = 3,  // 完全就绪
};

enum class Stage : uint8_t {
    Infra        = 0,  // 内存, 日志, 线程池, 任务调度器
    Platform     = 1,  // 窗口, 输入, 文件系统, 网络 socket
    Foundation   = 2,  // 资源/资产, 配置, 序列化, 脚本 VM
    Presentation = 3,  // 渲染, 音频, UI
    Simulation   = 4,  // 物理, 导航, AI, 世界
    Gameplay     = 5,  // 关卡, 玩家, 游戏逻辑
};

class DependencyBuilder {
public:
    // @notice 硬依赖 对方必须存在且达到 Level
    DependencyBuilder& require(std::string_view Name, Readiness Level);
    // @notice 软依赖 对方不存在或失败时，本系统可降级启动
    DependencyBuilder& requireOptionally(std::string_view Name, Readiness Level);

    // 声明所属阶段
    DependencyBuilder& inStage(Stage S);
};

class InitializeReporter {


};


class ShutdownReporter {


};

struct InitializeRequest {
    EngineContext Context;
    // TaskScheduler&      Scheduler;   // 提交异步工作
    std::stop_token        CancelToken; // 取消令牌（回滚 / 热重载）
    InitializeReporter&    Reporter;    // 上报进度, 发布就绪级别
};

struct ShutdownRequest {
    std::stop_token CancelToken;
    ShutdownReporter& Reporter;
};

struct InitializeResult {
    Readiness Level;
    std::error_code Error;
};

template <typename DerivedSubsystemType>
class IEngineSubsystem {
public:
    virtual ~IEngineSubsystem() = default;

    virtual std::string_view name() const noexcept = 0;

    // 注册期声明依赖（构建 DAG 用）
    virtual void declare(DependencyBuilder& deps) {}

    // 初始化：一个协程，逐级推进，每级之间发布就绪
    /*
    virtual Task<InitializeRequest> initialize(InitializeRequest Req) = 0;

    // 帧更新（就绪后才被 tick）
    virtual void tick(const TickContext& ctx) {}

    // 关闭：从当前级别逐级降级
    virtual Task<void> shutdown(ShutdownRequest req) = 0;
    */

};
}

#endif //PICTOR_ENGINESUBSYSTEM_HPP
