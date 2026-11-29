# Infra — foundation utilities, split into self-contained sub-modules:
#   common     — shared low-level building blocks (Basic / Exception), no deps.
#   containers — header-only containers, depends on common.
#   functions  — header-only utilities (FileWriter / Optional / Tag).
#   memory     — sharded high-performance allocator (AllocatorFacade entry).
#   serde      — serialization (INI reader), depends on common + containers.
#   tracer     — tracing/benchmarking, depends on common + containers.
#   string     — string library, depends on common; Unicode heavy tables ship as
#                the InfraStringUnicode static library (trim by not linking it).
add_subdirectory(common)
add_subdirectory(containers)
add_subdirectory(memory)
add_subdirectory(serde)
add_subdirectory(tracer)
add_subdirectory(string)

# Umbrella target so consumers that want the whole infra can link a single
# target; include directories and compile features flow through the modules.
add_library(Infra INTERFACE)
target_link_libraries(Infra INTERFACE InfraCommon InfraContainers InfraMemory InfraSerde InfraTracer InfraString)
