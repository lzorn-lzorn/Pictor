# launcher — 启动模块(三件套, 均为进程启动路径上的基础设施):
#   * host     — 宿主基础设施(InfraModuleLoader 动态库加载 / InfraLauncher
#                宿主启动流程 / InfraMain 入口注入);
#   * watchdog — 跨进程游戏线程监控子系统(InfraWatchdogClient + PictorWatchdog);
#   * driver   — 底层启动框架(InfraDriver: 内存/日志/任务池/窗口/RHI + watchdog 接线).
#
# 添加顺序: watchdog 先于 driver(InfraDriver 链接 InfraWatchdogClient, 目标须
# 已存在); host 无依赖, 顺序无关.
add_subdirectory(host)
add_subdirectory(watchdog)
add_subdirectory(driver)
