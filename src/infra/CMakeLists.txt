# Infra — foundation utilities, split into self-contained sub-modules:
#   common     — shared low-level building blocks (Basic / Exception), no deps.
#   math       — hash algorithms unified entry (xxHash64 / FNV-1a / finalizers),
#                header-only, depends on common.
#   containers — header-only containers, depends on common.
#   functions  — header-only utilities (FileWriter / Optional / Tag).
#   memory     — sharded high-performance allocator (AllocatorFacade entry).
#   task       — task system: coroutine Task, work-stealing WorkerPool,
#                dependency-graph kernel (TaskGraph), TaskScope/ParallelFor.
#   serde      — serialization (INI reader), depends on common + containers.
#   tracer     — tracing/benchmarking, depends on common + containers.
#   event      — event system: SingleThread/ThreadSafe buses + EventSystem registry,
#                depends on common + containers + memory.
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
add_subdirectory(event)
add_subdirectory(logger)
add_subdirectory(string)
add_subdirectory(asset)

# Umbrella target so consumers that want the whole infra can link a single
# target; include directories and compile features flow through the modules.
#
# Infra 是聚合归档: OBJECT 库(InfraMemory / InfraTask / InfraFunctions /
# InfraEvent / InfraSerde / InfraStringUnicode)经 INTERFACE 库链接时对象文件
# 不会传播到最终链接行(CMake 限制), 因此以 $<TARGET_OBJECTS> 聚合为单个
# 静态归档; INTERFACE 模块(头文件库)经 PUBLIC 链接传播用法要求.
add_library(Infra STATIC
    Infra.hpp    # 统一入口头: 外部 include <infra/Infra.hpp> 即得全部公共能力
    $<TARGET_OBJECTS:InfraFunctions>
    $<TARGET_OBJECTS:InfraAsset>
    $<TARGET_OBJECTS:InfraMemory>
    $<TARGET_OBJECTS:InfraTask>
    $<TARGET_OBJECTS:InfraEvent>
    $<TARGET_OBJECTS:InfraSerde>
    $<TARGET_OBJECTS:InfraStringUnicode>
)
target_link_libraries(Infra PUBLIC InfraCommon InfraMath InfraContainers InfraFunctions InfraAsset InfraMemory InfraTask InfraSerde InfraTracer InfraEvent InfraLogger InfraString)

# platform / rhi depend on the Infra umbrella target (and rhi also on
# GenericPlatform), so they are added after it exists.
add_subdirectory(platform)
add_subdirectory(image)
add_subdirectory(texture)
add_subdirectory(rhi)

# watchdog — 跨进程游戏线程监控子系统(依赖 platform 的 PlatformOs 叶子目标,
# 必须后置于 platform 添加).
add_subdirectory(watchdog)

# host — 宿主基础设施(动态库加载封装 + main 入口); driver — 底层启动框架
# (依赖 platform/rhi 目标, 必须后置添加).
add_subdirectory(host)
add_subdirectory(driver)
