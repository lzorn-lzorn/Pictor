cmake_minimum_required(VERSION 3.28)

# Pictor — 宿主程序 + 可选引擎动态库 + 游戏模块(Vulkan 渲染, SDL3 底座).
# LANGUAGES 含 C: external/KTX-Software(libktx)为 C 库, 经 add_subdirectory 全源码构建.
project(Pictor LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 构建模式只保留 Debug / Release(多配置生成器同样收窄).
set(CMAKE_CONFIGURATION_TYPES Debug Release CACHE STRING "" FORCE)

# MSVC C4324("结构因对齐说明符被填充"): infra 大量类型按缓存行有意对齐
# (SpinLock / MPMCQueue / PerWorkerStats / TraceRing / 工作窃取双端队列 /
# 分配器元数据预算单元格等), 编译器为对齐插入的填充正是期望布局, 属预期
# 噪声; 关闭该单项提示, 其余警告仍按各目标的 /W4 生效.
add_compile_options($<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/wd4324>)

# MSVC C4251/C4275: 导出类含着 std:: 成员/非导出基类 —— 同工具链同 CRT 消费
# 是工程既定约束(见 infra/common/Export.hpp), 这些告警属预期噪声.
add_compile_options($<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/wd4251>)
add_compile_options($<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/wd4275>)

# 核心静态库(Infra/Mirfak/Caelum/Rhi)以导出模式编译: 它们内嵌于 Engine.dll,
# 符号经 Engine.dll 导出表供路径 A 的 Game.dll 消费(PICTOR_CORE_IMPORT 覆盖).
# 路径 B 的 Game 整库包含核心定义 → 导出指令随静态对象进入 Game.dll, 无害.
add_compile_definitions(PICTOR_CORE_EXPORT)

# 项目级 CMake 工具函数(如 pictor_enable_pic)必须在各子模块配置之前可用,
# 因此先于所有 add_subdirectory 引入.
include(cmake/Utilities.cmake)

# ---------------------------------------------------------------------------
# 模块拓扑(双路径, 一个编译选项):
#   PICTOR_WITH_ENGINE=ON (默认): 宿主加载 engine.dll → 引擎拉 game.dll;
#   PICTOR_WITH_ENGINE=OFF:       宿主直接加载 game.dll(游戏内嵌基础模块
#                                 自驱动主循环).
# 基础模块(Infra / Platform / Rhi / Mirfak / Caelum)默认全部构建, 内嵌于
# 根模块(Engine.dll 或 Game.dll), 每个进程恰好一个所有者; 渲染与 UI 始终
# 默认加入, 玩家唯一的选择是"拉不拉引擎".
# ---------------------------------------------------------------------------
option(PICTOR_WITH_ENGINE
       "经引擎模块加载游戏(ON); OFF = 宿主直接加载游戏(游戏内嵌基础模块)"
       ON)

# ---------------------------------------------------------------------------
# Modules — infra / caelum / mirfak 基础模块 + engine(可选)+ game(动态库).
# ---------------------------------------------------------------------------
add_subdirectory(src/infra)
add_subdirectory(src/caelum)
add_subdirectory(src/mirfak)

if(PICTOR_WITH_ENGINE)
    add_subdirectory(src/engine)
endif()

add_subdirectory(src/game)

# ---------------------------------------------------------------------------
# Cooker — 离线资产烘焙 CLI(headless; 复用 infra/asset 装配, 不链渲染).
# ---------------------------------------------------------------------------
option(PICTOR_BUILD_COOKER "构建离线资产烘焙 CLI(PictorCooker)" ON)
if(PICTOR_BUILD_COOKER)
    add_subdirectory(tools/cooker)
endif()

if(PICTOR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# 测试 — 独立开关(缺省关闭): 测试目标 EXCLUDE_FROM_ALL, 不进入默认构建;
# 开启后以 cmake --build build --target AssetTests 构建, ctest -R AssetTests 运行.
# ---------------------------------------------------------------------------
option(PICTOR_BUILD_TESTS "构建测试目标(AssetTests, EXCLUDE_FROM_ALL)" OFF)

# ---------------------------------------------------------------------------
# 宿主可执行文件 —— 入口可切换(SDL 式开关, 详见 docs/自定义宿主main.md):
#   PICTOR_CUSTOM_MAIN=OFF (默认): infra 注入 main(InfraMain 的 HostMain.cpp)
#      转发仓库默认 PictorMain(DefaultPictorMain.cpp)→ RunPictorHost, 即旧
#      "infra 劫持 main"行为: 加载根模块(engine.dll / game.dll)→ 调用其
#      C 链接入口 PictorRootEntry → 句柄析构自动卸载;
#   PICTOR_CUSTOM_MAIN=ON: 宿主改用使用者提供的 main(PICTOR_MAIN_SOURCE),
#      自动定义 PICTOR_MAIN_HANDLED(与 <infra/launcher/PictorMain.hpp> 契约
#      一致), 不链接 InfraMain. 使用者的 main 可调用 infra::RunPictorHost
#      复用模块化宿主流程, 或自行驱动 InfraDriver —— 后者链入 InfraDriver
#      静态库, 用分阶段 API 按需初始化各系统(内存/日志/watchdog/线程池/
#      底层UI/RHI, 见 docs/自定义宿主main.md §3).
# 两种形态共享 pictor_configure_host 的公共配置; 默认形态宿主不链接任何基础
# 模块(日志/内存/窗口全部由根模块内部的 InfraDriver 启动).
# ---------------------------------------------------------------------------
option(PICTOR_CUSTOM_MAIN
       "宿主可执行文件使用使用者提供的 main(PICTOR_MAIN_SOURCE), 而非 infra 注入的 main"
       OFF)
set(PICTOR_MAIN_SOURCE "" CACHE FILEPATH
    "PICTOR_CUSTOM_MAIN=ON 时作为宿主可执行文件入口的源文件(绝对或相对路径)")
option(PICTOR_BUILD_HOST
       "构建 Pictor 宿主可执行文件与运行期部署目标(外部经 add_subdirectory 消费时置 OFF)"
       ON)

if(PICTOR_BUILD_HOST)
    if(PICTOR_CUSTOM_MAIN)
        if(NOT PICTOR_MAIN_SOURCE)
            message(FATAL_ERROR
                "PICTOR_CUSTOM_MAIN=ON 要求用 -DPICTOR_MAIN_SOURCE=<使用者的 main 源文件> 指定入口")
        endif()
        get_filename_component(PICTOR_MAIN_SOURCE_ABS "${PICTOR_MAIN_SOURCE}"
            ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        add_executable(Pictor "${PICTOR_MAIN_SOURCE_ABS}")
        # 与 <infra/launcher/PictorMain.hpp> 契约一致: 使用者自持入口, 无注入.
        target_compile_definitions(Pictor PRIVATE PICTOR_MAIN_HANDLED)
        pictor_configure_host(Pictor)
        # 劫持 main 时把 InfraDriver 一并链入宿主: 使用者可自行驱动底层系统
        # (boot 全流程或分阶段 API —— initializeMemory / initializeLogger /
        # startWatchdog / initializeTaskPool / initializePlatform /
        # initializeRhi, 见 docs/自定义宿主main.md §3). InfraDriver 是静态
        # 归档, 只在符号被引用时拉入 —— 不驱动则不增重宿主. 单一所有者约定:
        # 自行驱动 InfraDriver 与经 infra::RunPictorHost 加载根模块(其内嵌
        # 自己的核心副本)二选一, 不能混用.
        target_link_libraries(Pictor PRIVATE InfraDriver)
    else()
        # 默认入口链: infra 的 main(InfraMain: HostMain.cpp)→ 仓库默认
        # PictorMain(DefaultPictorMain.cpp)→ RunPictorHost(InfraLauncher).
        # 可执行目标显式列出源文件(CMake 4 要求), 入口 TU 仍在 infra.
        add_executable(Pictor
            ${CMAKE_CURRENT_SOURCE_DIR}/src/infra/launcher/host/DefaultPictorMain.cpp)
        pictor_configure_host(Pictor InfraMain)
    endif()

# 运行期模块(engine.dll / game.dll / 第三方 DLL)拷贝到宿主旁, 开箱即跑.
# 根目录不感知模块内部依赖: RUNTIME_DLLS 由 CMake 按目标链接图展开.
if(PICTOR_WITH_ENGINE)
    set(PICTOR_RUNTIME_ITEMS $<TARGET_FILE:Engine> $<TARGET_RUNTIME_DLLS:Engine>)
    set(PICTOR_RUNTIME_DEPS Engine)
else()
    set(PICTOR_RUNTIME_DEPS)
endif()
# 运行期模块部署为独立目标(ALL): 只改 engine/game 模块时宿主不重链, 挂在
# Pictor POST_BUILD 上的拷贝不会触发 → bin/ 留旧模块(改了代码却跑旧逻辑).
# 独立目标按模块产物做依赖, 每次构建自动刷新 bin/ 下的模块副本.
add_custom_target(PictorDeploy ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${PICTOR_RUNTIME_ITEMS}
            $<TARGET_FILE:Game>
            $<TARGET_RUNTIME_DLLS:Game>
            $<TARGET_FILE:PictorWatchdog>
            $<TARGET_FILE_DIR:Pictor>
    DEPENDS ${PICTOR_RUNTIME_DEPS} Game PictorWatchdog Pictor
    COMMAND_EXPAND_LISTS
    COMMENT "Copying runtime modules next to the host"
    VERBATIM)
endif()  # PICTOR_BUILD_HOST

# ---------------------------------------------------------------------------
# 打包安装(Packaging) —— 策略脚本整份可替换.
#   install() 布局 / CPack / 图标 / 应用名注入全部收在 PICTOR_PACKAGE_SCRIPT;
#   换打包方案 = 复制该脚本改写后替换本变量指向, 各模块与根文件零改动.
#   输入变量(PICTOR_APP_NAME / PICTOR_APP_VERSION / PICTOR_APP_ICON 等)见脚本头.
# ---------------------------------------------------------------------------
option(PICTOR_ENABLE_PACKAGING
       "启用打包安装(install 规则 + CPack + 图标/应用名注入)"
       ON)
set(PICTOR_PACKAGE_SCRIPT "cmake/DefaultPacketInstall.cmake" CACHE FILEPATH
    "打包安装策略脚本(整体替换此脚本即可切换打包方案)")
if(PICTOR_ENABLE_PACKAGING)
    include("${PICTOR_PACKAGE_SCRIPT}")
endif()
