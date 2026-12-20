//
// ModuleManager.cpp — 子模块生命周期驱动实现
//

#include <engine/module/ModuleManager.hpp>

#include <infra/launcher/host/ModuleLoader.hpp>
#include <infra/logger/Logger.hpp>

#include <engine/initializer/Initializer.hpp>

#include <string>
#include <utility>

DECLARE_LOG_CATEGORY(LogEngine, "#7E57C2");
DECLARE_LOG_CATEGORY(LogModule, "#8D6E63");

namespace pictor {
namespace {

[[nodiscard]] constexpr char const* stateName(ESubModuleState const State) {
    switch (State) {
        case ESubModuleState::Loaded:          return "Loaded";
        case ESubModuleState::Registered:      return "Registered";
        case ESubModuleState::Initialized:     return "Initialized";
        case ESubModuleState::PostInitialized: return "PostInitialized";
        case ESubModuleState::PreShutdown:     return "PreShutdown";
        case ESubModuleState::Shutdown:        return "Shutdown";
        case ESubModuleState::Failed:          return "Failed";
    }
    return "Unknown";
}

// 内置模块的统一析构(注册时以本函数为删除器, 与动态模块的工厂析构并存)
void destroyStaticModule(ISubModule* Module) {
    delete Module;
}

} // namespace

ModuleManager::ModuleManager(Initializer& InInitializer)
    : Init(InInitializer) {
}

ModuleManager::~ModuleManager() {
    shutdown();
}

void ModuleManager::registerModule(std::unique_ptr<ISubModule> Module) {
    Modules.emplace_back(Module.release(), &destroyStaticModule);
    States.push_back(ESubModuleState::Loaded);
    LOG_INFO(LogModule, "已注册内置模块 '{}'", Modules.back()->name());
}

std::expected<void, infra::TaskError>
ModuleManager::loadModuleFromLibrary(std::filesystem::path const& Path, bool const Optional) {
    auto Loaded = infra::ModuleHandle::load(Path);
    if (!Loaded) {
        if (Optional) {
            LOG_WARNING(LogModule, "可选模块加载失败, 降级启动: {}", Loaded.error().Message);
            return {};
        }
        return std::unexpected(Loaded.error());
    }

    auto Create = infra::loadModuleSymbol<CreateSubModuleFn>(*Loaded, PictorCreateSubModuleSymbol);
    if (!Create) {
        if (Optional) {
            LOG_WARNING(LogModule, "可选模块缺失工厂符号, 降级启动: {}", Create.error().Message);
            return {};
        }
        return std::unexpected(Create.error());
    }

    auto Destroy = infra::loadModuleSymbol<DestroySubModuleFn>(*Loaded, PictorDestroySubModuleSymbol);
    if (!Destroy) {
        if (Optional) {
            LOG_WARNING(LogModule, "可选模块缺失析构符号, 降级启动: {}", Destroy.error().Message);
            return {};
        }
        return std::unexpected(Destroy.error());
    }

    ISubModule* Instance = (*Create)();
    if (!Instance) {
        return std::unexpected(infra::makeScopeFailedError(
            "模块工厂返回空实例: " + Path.string()));
    }

    // 版本握手: 破坏性变更必须递增 PictorSubModuleApiVersion, 不匹配拒绝加载
    if (Instance->apiVersion() != PictorSubModuleApiVersion) {
        (*Destroy)(Instance);
        return std::unexpected(infra::makeGraphBuildError(
            "模块 API 版本不匹配(期望 " + std::to_string(PictorSubModuleApiVersion) +
            ", 实际 " + std::to_string(Instance->apiVersion()) + "): " + Path.string()));
    }

    Modules.emplace_back(Instance, *Destroy);
    DynamicHandles.push_back(std::move(*Loaded));
    States.push_back(ESubModuleState::Loaded);
    LOG_INFO(LogModule, "已加载模块 '{}' ({})", Instance->name(), Path.string());
    return {};
}

bool ModuleManager::hasModule(std::string_view const Name) const noexcept {
    for (auto const& Module : Modules) {
        if (Module->name() == Name) {
            return true;
        }
    }
    return false;
}

std::expected<void, infra::TaskError> ModuleManager::initialize() {
    if (IsInitialized) {
        return std::unexpected(infra::makeScopeFailedError("模块管理器已初始化"));
    }
    if (Modules.empty()) {
        return std::unexpected(infra::makeScopeFailedError("未注册任何子模块"));
    }

    // ② 模块级依赖声明 + 校验: 硬依赖必须存在, 软依赖缺失则降级启动.
    for (auto const& Module : Modules) {
        ModuleDependencyBuilder Deps;
        Module->declareDependencies(Deps);
        for (std::string_view Dep : Deps.HardDeps) {
            if (!hasModule(Dep)) {
                auto const Error = infra::makeGraphBuildError(
                    std::string("模块 '") + std::string(Module->name()) +
                    "' 硬依赖缺失的模块 '" + std::string(Dep) + "'");
                shutdown();
                return std::unexpected(Error);
            }
        }
        for (std::string_view Dep : Deps.SoftDeps) {
            if (!hasModule(Dep)) {
                LOG_WARNING(LogModule, "模块 '{}' 软依赖 '{}' 缺失, 降级启动",
                            Module->name(), Dep);
            }
        }
    }

    // ③ 子系统注册: 所有权转移给引擎(Initializer 的注册表)
    for (size_t Index = 0; Index < Modules.size(); ++Index) {
        Modules[Index]->registerSubsystems(Init.getRegistry());
        States[Index] = ESubModuleState::Registered;
    }

    // ④ 模块级初始化(先于其子系统进入图执行)
    for (size_t Index = 0; Index < Modules.size(); ++Index) {
        auto Result = Modules[Index]->onInitialize();
        if (!Result) {
            LOG_ERROR(LogModule, "模块 '{}' 初始化失败: {}", Modules[Index]->name(),
                      Result.error().Message);
            shutdown();   // 回滚: 只回收已过 ④ 的模块(状态机保证幂等)
            return Result;
        }
        States[Index] = ESubModuleState::Initialized;
    }

    // 子系统统一依赖图(跨模块并行执行, 尊重阶段/依赖/亲和/优先级)
    if (auto Result = Init.runSubsystems(); !Result) {
        LOG_ERROR(LogModule, "子系统图执行失败: {}", Result.error().Message);
        shutdown();
        return Result;
    }

    // ⑤ 全局就绪点: 跨模块接线
    for (size_t Index = 0; Index < Modules.size(); ++Index) {
        auto Result = Modules[Index]->onPostInitialize(Init.getRegistry());
        if (!Result) {
            LOG_ERROR(LogModule, "模块 '{}' 就绪接线失败: {}", Modules[Index]->name(),
                      Result.error().Message);
            shutdown();
            return Result;
        }
        States[Index] = ESubModuleState::PostInitialized;
    }

    IsInitialized = true;
    LOG_INFO(LogEngine, "全部模块就绪(renderer/ui 内置, game 动态加载)");
    return {};
}

std::expected<void, infra::TaskError> ModuleManager::tick() {
    if (!IsInitialized) {
        return std::unexpected(infra::makeScopeFailedError("模块未初始化"));
    }

    auto const Now = std::chrono::steady_clock::now();
    float const DeltaSeconds = LastTick
        ? std::chrono::duration<float>(Now - *LastTick).count()
        : 0.0f;
    LastTick = Now;

    for (auto const& Module : Modules) {
        auto Result = Module->tick(DeltaSeconds);
        if (!Result) {
            return Result;   // QuitRequested / 故障 —— 引擎停止主循环
        }
    }

    // TODO: 运行期主线程命名队列 + 帮忙执行
    //       Init.getTaskPool().pumpNamed(infra::ENamedThread::Main);
    return {};
}

void ModuleManager::shutdown() noexcept {
    // ⑦ 全局关闭前广播(模块级逆序; 只对已过 ④ 的存活模块)
    for (size_t Index = Modules.size(); Index-- > 0;) {
        if (States[Index] == ESubModuleState::Initialized ||
            States[Index] == ESubModuleState::PostInitialized) {
            Modules[Index]->onPreShutdown();
            States[Index] = ESubModuleState::PreShutdown;
        }
    }

    // 子系统逆拓扑关闭(幂等; gameplay 先于 renderer)
    Init.shutdownSubsystems();

    // ⑧ 模块级释放(模块级逆序; 实例与库句柄随管理器析构)
    for (size_t Index = Modules.size(); Index-- > 0;) {
        if (States[Index] == ESubModuleState::PreShutdown) {
            LOG_INFO(LogModule, "关闭模块 '{}'(状态 {})", Modules[Index]->name(),
                     stateName(States[Index]));
            Modules[Index]->onShutdown();
            States[Index] = ESubModuleState::Shutdown;
        }
    }
    IsInitialized = false;
}

} // namespace pictor
