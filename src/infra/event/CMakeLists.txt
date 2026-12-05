
# Event — 事件总线:SingleThreadEventBus / ThreadSafeEventBus 双总线 + EventSystem 注册中心。
# 零 RTTI;依赖 common + containers + memory(EngineAllocator)。
add_library(InfraEvent STATIC
        EventBus.cpp
        EventSystem.cpp
)

target_include_directories(InfraEvent PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraEvent PUBLIC cxx_std_23)

target_link_libraries(InfraEvent PUBLIC InfraCommon InfraContainers InfraMemory)
