# Infra — foundation utilities, split into self-contained sub-modules:
#   common     — shared low-level building blocks (Basic / Exception / Url),
#                header-only except Url (InfraCommonUrl OBJECT).
#   math       — hash algorithms unified entry (xxHash64 / FNV-1a / finalizers),
#                header-only, depends on common.
#   containers — header-only containers, depends on common.
#   functions  — header-only utilities (FileWriter / Optional / Tag).
#   memory     — sharded high-performance allocator (AllocatorFacade entry).
#   task       — task system: coroutine Task, work-stealing WorkerPool,
#                dependency-graph kernel (TaskGraph), TaskScope/ParallelFor.
#   serde      — serialization (INI reader), depends on common + containers.
#   wasm       — WebAssembly 宿主桥接(infra/wasm, header-only + WAMR vmlib),
#                optional via PICTOR_WITH_WASM.
#   tracer     — tracing/benchmarking, depends on common + containers.
#   eventbus   — 解耦角色化事件总线: EventHub 注册中心 + 角色表 + 每事件事件池,
#                能力句柄保证单向性; depends on common + containers + memory + logger.
#   logger     — 异步多线程日志系统: Logger 单例 + MPSC 环形队列 + 后台线程 /
#                手动帧泵两种消费模式, 输出屏幕/编辑器控制台/程序控制台/文件.
#   string     — string library, depends on common + math; Unicode heavy tables
#                ship as the InfraStringUnicode static library (trim by not linking it).
#   platform   — GenericApplication 平台抽象: 平台无关前端(窗口/显示器/
#                事件/呈现面/服务/字体六子模块 + time 时间原语) + 可插拔
#                后端(SDL3 底座, Null/Mock 测试后端); SDL3 在
#                platform/CMakeLists.txt 内 vendoring, 仅 PlatformSDL3
#                目标链接它; PlatformFont 为字体文本后端(FreeType +
#                HarfBuzz: 解析/整形/光栅化/排版).
#   rhi        — Vulkan render hardware interface; Vulkan headers, DXC and
#                HLSL→SPIR-V shader compilation are all configured inside
#                rhi/CMakeLists.txt.
add_subdirectory(common)
add_subdirectory(math)
add_subdirectory(containers)
add_subdirectory(functions)
add_subdirectory(memory)
add_subdirectory(task)
add_subdirectory(serde)
add_subdirectory(tracer)
add_subdirectory(eventbus)
add_subdirectory(logger)
add_subdirectory(string)
add_subdirectory(asset)
add_subdirectory(xml)

# wasm — WebAssembly 宿主桥接模块(header-only)+ WAMR 解释器核心(vmlib)。
# 独立开关; 消费者以 <infra/wasm/WasmHost.hpp> / <infra/wasm/WasmRuntime.hpp>
# 直接包含并链接 InfraWasm, 不进入 Infra 聚合归档。
option(PICTOR_WITH_WASM "构建 WebAssembly 宿主桥接模块(infra/wasm + WAMR 解释器)" ON)
if(PICTOR_WITH_WASM)
    add_subdirectory(wasm)
endif()

# Umbrella target so consumers that want the whole infra can link a single
# target; include directories and compile features flow through the modules.
#
# Infra 是聚合归档: OBJECT 库(InfraCommonUrl / InfraMemory / InfraTask /
# InfraFunctions / InfraEventBus / InfraSerde / InfraStringUnicode)经 INTERFACE
# 库链接时对象文件不会传播到最终链接行(CMake 限制), 因此以 $<TARGET_OBJECTS>
# 聚合为单个静态归档; INTERFACE 模块(头文件库)经 PUBLIC 链接传播用法要求.
add_library(Infra STATIC
    Infra.hpp    # 统一入口头: 外部 include <infra/Infra.hpp> 即得全部公共能力
    $<TARGET_OBJECTS:InfraCommonUrl>
    $<TARGET_OBJECTS:InfraFunctions>
    $<TARGET_OBJECTS:InfraAsset>
    $<TARGET_OBJECTS:InfraMemory>
    $<TARGET_OBJECTS:InfraTask>
    $<TARGET_OBJECTS:InfraEventBus>
    $<TARGET_OBJECTS:InfraSerde>
    $<TARGET_OBJECTS:InfraStringUnicode>
)
target_link_libraries(Infra PUBLIC InfraCommon InfraMath InfraContainers InfraFunctions InfraAsset InfraMemory InfraTask InfraSerde InfraTracer InfraEventBus InfraLogger InfraString)
# 资产内容身份哈希(BLAKE3-256): 符号只被 InfraAsset 对象引用, 归档内解析;
# PRIVATE(LINK_ONLY 传播)保证消费方链接行自动带上 Blake3 而不暴露其头.
target_link_libraries(Infra PRIVATE BLAKE3::blake3)

# platform / rhi depend on the Infra umbrella target (and rhi also on
# GenericPlatform), so they are added after it exists.
add_subdirectory(platform)
add_subdirectory(rhi)

# fontcook — 字体烹饪模块: 位于 asset/ 下(资产域模块同层); 依赖 platform 内
# 私有 freetyped/harfbuzz 目标(CMake 目标全局可见), 故后置于 platform;
# 不进 Infra 伞形目标.
add_subdirectory(asset/fontcook)

# launcher — 启动模块(host 宿主入口 / watchdog 跨进程监控 / driver 底层启动
# 框架): 依赖 platform / rhi 目标, 必须后置添加.
add_subdirectory(launcher)
