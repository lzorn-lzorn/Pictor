#pragma once

#include <infra/platform/IApplicationBackend.hpp>
#include <infra/platform/IEventSource.hpp>
#include <infra/platform/IMonitorManager.hpp>
#include <infra/platform/PlatformEventBus.hpp>
#include <infra/platform/IServices.hpp>
#include <infra/platform/ISurfaceManager.hpp>
#include <infra/platform/IWindowManager.hpp>
#include <infra/platform/font/IFontManager.hpp>

#include <functional>
#include <memory>
#include <string>

namespace infra {

// ============================ 初始化参数 ===================================

/**
 * @brief 平台初始化参数(移动语义, 一次性传入).
 */
struct AppInitDescriptor {
    std::string AppName{"Pictor"};                 ///< 应用名(UTF-8, 日志与系统集成用)
    std::unique_ptr<IApplicationBackend> Backend;  ///< 平台后端实例(必填; 见 backends/)
    ISurfaceProvider *SurfaceProvider{nullptr};    ///< RHI 呈现面提供者(可为空, 稍后注册)
    uint64_t EventFilterMask{EventFilterAll};      ///< 初始事件过滤掩码
};

// ============================ 接口 =========================================

/**
 * @brief 平台抽象门面接口: 生命周期 + 五子模块访问 + 能力查询.
 * @note 线程契约: init/shutdown 与全部子模块调用须在主线程; 事件投递
 *       (IEventSource::post)任意线程可调用.
 */
class IGenericApplication {
public:
    virtual ~IGenericApplication() = default;

    /**
     * @brief 初始化平台(后端初始化 → 能力上报 → 显示器快照).
     * @param Desc 初始化参数(后端实例随参数转移所有权)
     * @return 成功返回 true; 失败返回 false 并设置 lastError.
     * @note 重复调用前应先 shutdown; 已初始化时返回 true.
     */
    [[nodiscard]] virtual bool initialize(AppInitDescriptor Desc) = 0;

    /// @brief 关闭平台(幂等; 逆序: surface → 窗口 → 后端).
    virtual void shutdown() noexcept = 0;

    /// @brief 平台是否已初始化.
    [[nodiscard]] virtual bool isInitialized() const noexcept = 0;

    /// @brief 当前应用生命周期状态(由后端事件驱动).
    [[nodiscard]] virtual EAppLifecycle getLifecycle() const noexcept = 0;

    /// @brief 当前后端能力(降级与分支依据).
    [[nodiscard]] virtual AppCapabilities const& getCapabilities() const noexcept = 0;

    // ---- 子模块访问(初始化后有效) ----
    [[nodiscard]] virtual IWindowManager& getWindowManager() noexcept = 0;
    [[nodiscard]] virtual IMonitorManager& getMonitorManager() noexcept = 0;
    [[nodiscard]] virtual IEventSource& getEventSource() noexcept = 0;
    [[nodiscard]] virtual ISurfaceManager& getSurfaceManager() noexcept = 0;
    [[nodiscard]] virtual IServices& getServices() noexcept = 0;
    [[nodiscard]] virtual IFontManager& getFontManager() noexcept = 0;

    /**
     * @brief 平台事件总线接入(总线接线/转投桥/发布资格授予; 初始化后有效).
     * @return 总线接入实例; 未初始化时为 nullptr.
     * @note 订阅经 EventHub::acquireBusView("Platform") 取得只读视图;
     *       可消费形态(void(const E&, bool&))需先 grantPublisher(消费权随
     *       发布资格); 合成事件注入仍走 IEventSource::post, 不经总线发布.
     */
    [[nodiscard]] virtual PlatformEventBus* getEventBus() noexcept = 0;

    /**
     * @brief 当前后端实例(诊断/测试用; 业务代码不应持有).
     * @return 后端指针; 未注入后端时返回 nullptr.
     */
    [[nodiscard]] virtual IApplicationBackend *getBackend() noexcept = 0;

    /**
     * @brief 投递任意任务到主线程(B 方案延迟执行通道; 任意线程可调).
     * @note 任务在**下一帧帧首**、事件派发前、跨线程窗口命令之后按投递序
     *       执行; 任务须短小(主线程阻塞会拖慢整帧); 未初始化/已关闭时丢弃.
     */
    virtual void postDeferred(std::function<void()> Task) noexcept = 0;

    /**
     * @brief 主线程帧首消费延迟任务(由 InfraDriver::pollFrameInput 调用,
     *        业务代码通常不应直接调用).
     * @note 单任务异常被吞掉并记录, 其余任务继续执行; 与无异常构建
     *       (-fno-exceptions) 兼容.
     */
    virtual void executeDeferred() noexcept = 0;

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& lastError() const noexcept = 0;
};

} // namespace infra
