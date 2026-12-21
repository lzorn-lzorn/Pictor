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
# 宿主可执行文件 —— 唯一最终目标.
# 入口源文件 HostMain.cpp 位于 infra/launcher/host: 加载根模块(engine.dll /
# game.dll)→ 调用其 C 链接入口 PictorRootEntry → 句柄析构自动卸载. 宿主不
# 链接任何基础模块(日志/内存/窗口全部由根模块内部的 InfraDriver 启动).
# ---------------------------------------------------------------------------
add_executable(Pictor ${CMAKE_CURRENT_SOURCE_DIR}/src/infra/launcher/host/HostMain.cpp)
target_include_directories(Pictor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(Pictor PRIVATE InfraModuleLoader)
target_compile_definitions(Pictor PRIVATE
    PICTOR_WITH_ENGINE=$<BOOL:${PICTOR_WITH_ENGINE}>
    # 根/游戏模块的真实文件名由 CMake 注入(Windows: engine.dll/game.dll,
    # macOS: libEngine.dylib/libGame.so, Linux: libEngine.so/libGame.so),
    # 宿主与引擎不再硬编码 Windows 后缀.
    PICTOR_GAME_MODULE_NAME="$<TARGET_FILE_NAME:Game>")
if(PICTOR_WITH_ENGINE)
    target_compile_definitions(Pictor PRIVATE
        PICTOR_ENGINE_MODULE_NAME="$<TARGET_FILE_NAME:Engine>")
endif()

if(MSVC)
    target_compile_options(Pictor PRIVATE /W4 /utf-8)
else()
    target_compile_options(Pictor PRIVATE -Wall -Wextra)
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

# 最终二进制落点
set_target_properties(Pictor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
