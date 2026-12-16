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
#   string     — string library, depends on common + math; Unicode heavy tables
#                live in the InfraStringUnicode object library, merged into the
#                shared Infra below.
add_subdirectory(common)
add_subdirectory(math)
add_subdirectory(containers)
add_subdirectory(functions)
add_subdirectory(memory)
add_subdirectory(task)
add_subdirectory(serde)
add_subdirectory(tracer)
add_subdirectory(event)
add_subdirectory(string)

# Infra — umbrella target: 全部 infra 子模块打包为【一个】共享库(动态库).
# 消费者链接 Infra 即同时获得:
#   1) 实现 —— 各编译型子模块(OBJECT 库)的目标文件经此处直接链接, 整体并入
#      libInfra 动态库, 不再生成独立归档文件;
#   2) 用法要求 —— 头文件目录 / 编译定义 / 编译特性经各子模块的 PUBLIC 链接
#      传播, 与之前 INTERFACE 版本的消费者接口完全一致.
#
# 注意: 对象经 target_link_libraries 直接链接 OBJECT 库即可并入本目标,
# 但对象【不会】穿过 INTERFACE 库传播 —— 因此 InfraStringUnicode 虽已被
# InfraString(INTERFACE) 引用, 这里仍须显式列出一次, 否则 Unicode 重表
# 不会被编进动态库.
add_library(Infra SHARED)

target_link_libraries(Infra PUBLIC
    InfraCommon InfraMath InfraContainers InfraFunctions
    InfraMemory InfraTask InfraSerde InfraTracer InfraEvent InfraString
    InfraStringUnicode
)

# 对象要进入共享库必须是位置无关代码; 各 OBJECT 子模块统一在此开启 PIC
# (cmake/Utilities.cmake).
pictor_enable_pic(
    InfraFunctions InfraMemory InfraTask InfraSerde InfraEvent InfraStringUnicode
)

# Windows: 源码没有显式 __declspec(dllexport), 打开自动导出使 DLL 携带全部
# 符号(ELF / Mach-O 默认导出全部符号, 无需处理).
set_target_properties(Infra PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
