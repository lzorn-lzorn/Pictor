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
#                ship as the InfraStringUnicode static library (trim by not linking it).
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

# Umbrella target so consumers that want the whole infra can link a single
# target; include directories and compile features flow through the modules.
add_library(Infra INTERFACE)
target_link_libraries(Infra INTERFACE InfraCommon InfraMath InfraContainers InfraFunctions InfraMemory InfraTask InfraSerde InfraTracer InfraEvent InfraString)
