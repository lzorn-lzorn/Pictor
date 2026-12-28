# EventBus — 解耦角色化事件总线: EventHub 总线注册中心 + 角色表(发布者/
# 监听者)+ 每事件事件池; 能力句柄(BusOwner / BusView / PublishHandle)保证
# "只读监听、禁止反发"的单向性。零 RTTI。
# 依赖 common + containers + memory(EngineAllocator / AllocatorFacade)
#       + logger(LogEventBus 类别日志)。
# OBJECT 库: 目标文件由伞形目标 Infra(共享库)整体打包, 不再独立归档。
add_library(InfraEventBus OBJECT
        EventHub.cpp
        impl/EventBus.cpp
)

target_include_directories(InfraEventBus PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraEventBus PUBLIC cxx_std_23)

target_link_libraries(InfraEventBus PUBLIC InfraCommon InfraContainers InfraMemory InfraLogger)

# 句柄模板内含 LOG 宏调用(实例化于消费方 TU), __VA_OPT__ 需要一致的
# 预处理器模式, 故 PUBLIC 传播; 与 InfraSerde 的做法一致。
if(MSVC)
    target_compile_options(InfraEventBus PRIVATE /W4 /utf-8)
    target_compile_options(InfraEventBus PUBLIC /Zc:preprocessor)
else()
    target_compile_options(InfraEventBus PRIVATE -Wall -Wextra)
endif()
