# InfraLogger — 异步多线程日志系统: Logger 单例 + MPSC 环形队列 + 后台线程 /
# 手动帧泵两种消费模式; 输出屏幕 / 编辑器控制台 / 程序控制台 / 文件四类
# 目的地, 支持自定义 sink 与 Message 序列化.
# depends on common(AtomicShared) + containers(RingBuffer) + functions(Flags).
add_library(InfraLogger STATIC
        Logger.cpp
)

# 暴露 src/ 作为 include 根, 使 <infra/logger/...> 前缀可用.
target_include_directories(InfraLogger PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraLogger PUBLIC cxx_std_23)

# 依赖经 PUBLIC 传播: 单独链接 InfraLogger 的消费者在链接期即可获得实现.
target_link_libraries(InfraLogger PUBLIC InfraCommon InfraContainers InfraFunctions)

if(MSVC)
    target_compile_options(InfraLogger PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraLogger PRIVATE -Wall -Wextra)
endif()
