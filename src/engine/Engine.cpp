//
// Engine.cpp — 引擎外壳实现(组合 Initializer 与 ModuleManager)
//

#include <engine/Engine.hpp>

#include <infra/launcher/driver/InfraDriver.hpp>

#include <engine/initializer/Initializer.hpp>
#include <engine/module/ModuleManager.hpp>
#include <engine/module/RenderModule.hpp>
#include <engine/module/UIModule.hpp>

#include <exception>
#include <filesystem>
#include <string>

#if defined(_WIN32)
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

namespace pictor {
namespace {

// 当前模块(Engine.dll / libEngine.dylib / libEngine.so)所在目录.
// 游戏模块在构建树中与引擎同置 bin/, 在安装树中同置 lib/ —— 一律以引擎
// 自身位置为基准解析同级 game 模块, 两种布局无需区分.
[[nodiscard]] std::filesystem::path ownModuleDirectory() {
#if defined(_WIN32)
    HMODULE Handle = nullptr;
    if (::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&ownModuleDirectory), &Handle)) {
        wchar_t Buffer[MAX_PATH]{};
        if (::GetModuleFileNameW(Handle, Buffer, MAX_PATH) > 0) {
            return std::filesystem::path(Buffer).parent_path();
        }
    }
#else
    Dl_info Info{};
    if (::dladdr(reinterpret_cast<void*>(&ownModuleDirectory), &Info) && Info.dli_fname) {
        return std::filesystem::path(Info.dli_fname).parent_path();
    }
#endif
    return {};
}

} // namespace

Engine& Engine::self() noexcept {
    static Engine GEngine;
    return GEngine;
}

Engine::~Engine() = default;

std::expected<void, infra::TaskError> Engine::initialize(EngineConfig const& Config, infra::InfraDriver& Driver) {
    DriverPtr = &Driver;

    // —— 引擎初始化器: 接入底座(infra 已初始化: 内存/日志/watchdog/线程池/
    //    底层UI/RHI), 建立子系统注册表 ——
    InitializerPtr = std::make_unique<Initializer>();
    InitializerPtr->bootstrap(Config, Driver);

    // 模块管理器 + 内置模块: 注册顺序 = tick 顺序 = 关闭逆序
    //   renderer(mirfak 渲染服务)→ ui(caelum 框架)→ game(动态加载)
    ModuleManagerPtr = std::make_unique<ModuleManager>(*InitializerPtr);
    ModuleManagerPtr->registerModule(std::make_unique<RenderModule>(Driver));
    ModuleManagerPtr->registerModule(std::make_unique<UIModule>());

    // 游戏模块路径解析: 裸名(缺省 "game.dll"/"libGame.so")优先按引擎同级目录
    // 解析 —— 构建树(模块平铺 bin/)与安装树(模块同置 lib/)均命中; 同级
    // 不存在则保持配置原值(显式路径/相对路径), 交平台 loader 兜底.
    std::filesystem::path GameModulePath = Config.GameModule;
    if (!GameModulePath.is_absolute() && !GameModulePath.has_parent_path()) {
        std::error_code Ec;
        std::filesystem::path const Sibling = ownModuleDirectory() / GameModulePath;
        if (std::filesystem::exists(Sibling, Ec) && !Ec) {
            GameModulePath = Sibling;
        }
    }

    // 游戏模块: 运行时从动态库加载(换游戏 = 换文件/改配置, 不重链引擎)
    if (auto Result = ModuleManagerPtr->loadModuleFromLibrary(GameModulePath, /*Optional=*/false); !Result) {
        shutdown();   // 回滚(幂等)
        return Result;
    }

    // —— 执行引擎初始化器: 模块生命周期 ②~⑤(子系统注册 → 依赖图并行执行 =
    //    启动引擎系统 → 跨模块接线); 末段由 GameplaySubsystem(Stage::Gameplay)
    //    拉起 Game —— 初始化完成之后拉起 Game 模块 ——
    if (auto Result = ModuleManagerPtr->initialize(); !Result) {
        shutdown();   // 回滚(幂等): 模块 ⑦⑧ → 子系统逆拓扑
        return Result;
    }
    return {};
}

std::expected<void, infra::TaskError> Engine::tick() {
    if (!ModuleManagerPtr) {
        return std::unexpected(infra::makeScopeFailedError("引擎未初始化"));
    }
    return ModuleManagerPtr->tick();
}

std::expected<int, infra::TaskError> Engine::loop() noexcept {
    try {
        for (;;) {
            auto const Result = tick();
            if (Result) {
                continue;
            }
            // 值通道携带停止原因: 退出请求是正常停止(退出码 0), 其余为故障
            if (Result.error().Code == infra::makeTaskErrorCode(infra::ETaskErrorCode::QuitRequested)) {
                return 0;
            }
            return std::unexpected(Result.error());
        }
    } catch (std::exception const& Error) {
        // 冷路径异常: 不应发生的故障, 转为值通道错误带出
        return std::unexpected(infra::makeScopeFailedError(
            std::string("主循环异常: ") + Error.what()));
    } catch (...) {
        return std::unexpected(infra::makeScopeFailedError("主循环未知异常"));
    }
}

void Engine::shutdown() noexcept {
    if (ModuleManagerPtr) {
        ModuleManagerPtr->shutdown();   // 模块 ⑦⑧ + 子系统逆拓扑(幂等)
    }
    if (InitializerPtr) {
        // 子系统逆拓扑关闭 + 注册表析构(子系统对象随注册表释放)。
        // 顺序约束: 注册表析构必须发生在 ModuleManager 析构(game.dll 卸载)
        // 之前 —— GameplaySubsystem 的代码位于 game.dll, 库卸载后析构会
        // 跳入已卸载地址(default_delete<IEngineSubsystem> → 0xC0000005)。
        InitializerPtr->shutdown();
    }
    if (ModuleManagerPtr) {
        ModuleManagerPtr.reset();       // 模块实例析构 → 动态库句柄随管理器中释放
    }
    if (InitializerPtr) {
        InitializerPtr.reset();         // Initializer 对象析构(幂等兜底)
    }
    DriverPtr = nullptr;
}

infra::WorkerPool& Engine::getTaskPool() noexcept {
    return DriverPtr->getTaskPool();
}

} // namespace pictor
