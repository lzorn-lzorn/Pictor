#pragma once
// ============================================================================
// EngineSubsystem.hpp — 引擎子系统生命周期接口
// ============================================================================
//
// 引擎启动 = 一张依赖图: 每个子系统是一个图节点, 依赖是边.
//   * declare():      注册期声明硬依赖(require) / 软依赖(requireOptionally)与阶段;
//   * onInitialize(): 图节点执行体(业务失败走 std::expected<TaskError> 值通道);
//   * onShutdown():   逆拓扑关闭(必须幂等).
//
// 约定: 类型大驼峰, 枚举 E- 前缀, 函数小驼峰动词开头, 成员无后置下划线.

#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

#include <infra/task/TaskError.hpp>
#include <infra/task/TaskGraph.hpp>
#include <infra/task/WorkerPool.hpp>

namespace pictor {

// 就绪级别: 对象已注册 → 核心可用 → 可交互 → 完全就绪
enum class EReadiness : uint8_t {
    Registered   = 0,  // 对象已注册, 什么都没做
    CoreReady    = 1,  // 核心可用: 能提供基础服务
    Interactive  = 2,  // 可交互: 主要能力开放
    FullyReady   = 3,  // 完全就绪
};

// 启动阶段(由早到晚)
enum class EStage : uint8_t {
    Infra        = 0,  // 内存 / 日志 / 线程池 / 任务调度(引导期, 不进图)
    Platform     = 1,  // 窗口 / 输入 / 文件系统 / 网络
    Foundation   = 2,  // 资源 / 配置 / 序列化 / 脚本 VM
    Presentation = 3,  // 渲染 / 音频 / UI
    Simulation   = 4,  // 物理 / 导航 / AI / 世界
    Gameplay     = 5,  // 关卡 / 玩家 / 游戏逻辑
};

// 注册期声明记录
struct SubsystemDecl {
    std::string_view Name;
    EStage Stage = EStage::Infra;
    std::vector<std::string_view> HardDeps;  // 硬依赖: 对方必须存在
    std::vector<std::string_view> SoftDeps;  // 软依赖: 对方缺失时降级启动
};

// 依赖声明构建器(declare() 期间使用)
class DependencyBuilder {
public:
    explicit DependencyBuilder(SubsystemDecl& InDecl) noexcept : Decl(&InDecl) {}

    // 硬依赖: 对方必须存在且达到指定就绪级别
    DependencyBuilder& require(std::string_view Name, EReadiness /*Level*/) {
        Decl->HardDeps.push_back(Name);
        return *this;
    }
    // 软依赖: 对方不存在或失败时, 本系统可降级启动
    DependencyBuilder& requireOptionally(std::string_view Name, EReadiness /*Level*/) {
        Decl->SoftDeps.push_back(Name);
        return *this;
    }
    // 声明所属阶段
    DependencyBuilder& inStage(EStage Stage) {
        Decl->Stage = Stage;
        return *this;
    }

private:
    SubsystemDecl* Decl = nullptr;
};

// 引擎子系统接口
class IEngineSubsystem {
public:
    virtual ~IEngineSubsystem() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    // 执行优先级(默认 Normal; 关键子系统可重载为 High/Critical)
    [[nodiscard]] virtual infra::EPriority priority() const noexcept { return infra::EPriority::Normal; }
    // 执行亲和(默认 Any; 需要主线程的子系统重载为 Main)
    [[nodiscard]] virtual infra::ENamedThread affinity() const noexcept { return infra::ENamedThread::Any; }

    // 注册期声明依赖(构建 DAG 用); 默认无依赖
    virtual void declare(DependencyBuilder& /*Deps*/) {}

    // 图节点执行体: 业务失败走值通道
    virtual std::expected<void, infra::TaskError> onInitialize(infra::JobContext& Ctx) = 0;

    // 逆拓扑关闭(必须幂等)
    virtual void onShutdown() noexcept = 0;
};

// 初始化节点 thunk(裸函数指针; 状态经 JobContext::getUser 取得)
inline std::expected<void, infra::TaskError> initSubsystemThunk(infra::JobContext& Ctx) {
    return static_cast<IEngineSubsystem*>(Ctx.getUser())->onInitialize(Ctx);
}

// 关闭节点 thunk(供可选的反向关闭图)
inline std::expected<void, infra::TaskError> shutdownSubsystemThunk(infra::JobContext& Ctx) {
    static_cast<IEngineSubsystem*>(Ctx.getUser())->onShutdown();
    return {};
}

} // namespace pictor
