cmake_minimum_required(VERSION 3.28)

# Pictor — a minimal Vulkan 1.0 triangle rendered into an SDL3 window.
project(Pictor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# MSVC C4324("结构因对齐说明符被填充"): infra 大量类型按缓存行有意对齐
# (SpinLock / MPMCQueue / PerWorkerStats / TraceRing / 工作窃取双端队列 /
# 分配器元数据预算单元格等), 编译器为对齐插入的填充正是期望布局, 属预期
# 噪声; 关闭该单项提示, 其余警告仍按各目标的 /W4 生效.
add_compile_options($<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/wd4324>)

# 项目级 CMake 工具函数(如 pictor_enable_pic)必须在各子模块配置之前可用,
# 因此先于所有 add_subdirectory 引入.
include(cmake/Utilities.cmake)

# ---------------------------------------------------------------------------
# Modules — infra / engine / game 三个平级模块, 各自拥有独立的构建逻辑与依赖.
# ---------------------------------------------------------------------------
add_subdirectory(src/infra)
add_subdirectory(src/engine)
add_subdirectory(src/game)

# ---------------------------------------------------------------------------
# Caelum — 引擎无关的 UI 框架(独立静态库; 依赖 infra 的数学/字符串/字体
# 低层(PlatformFont)三块, 不依赖 engine; 引擎后续基于它构建 editor,
# 经 IUIRenderer 与事件注入接口接入).
# ---------------------------------------------------------------------------
add_subdirectory(src/caelum)

# ---------------------------------------------------------------------------
# Mirfak — 引擎级渲染框架(独立模块, 仅依赖 infra; 帧图/材质/场景/UI/离线).
# ---------------------------------------------------------------------------
add_subdirectory(src/mirfak)

# ---------------------------------------------------------------------------
# Tests — 默认关闭(只构建引擎); -DPICTOR_BUILD_TESTS=ON 时构建 InfraTests.
# ---------------------------------------------------------------------------
option(PICTOR_BUILD_TESTS "Build the InfraTests executable (unit tests + benchmarks)" OFF)
if(PICTOR_BUILD_TESTS)
    add_subdirectory(tests)
    add_subdirectory(src/caelum/tests)
    add_subdirectory(src/mirfak/tests)
endif()

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
# 默认只构建 Pictor 主程序; 测试经 -DPICTOR_BUILD_TESTS=ON 构建 InfraTests.
# 主程序走引擎完整流程(见 src/main.cpp 头注释): Engine/Initializer 编排子系统,
# renderer 子系统负责窗口 + RHI + mirfak 渲染服务, gameplay(Game)提供场景数据.
add_executable(Pictor src/main.cpp)

if(MSVC)
    target_compile_options(Pictor PRIVATE /W4 /utf-8)
else()
    target_compile_options(Pictor PRIVATE -Wall -Wextra)
endif()

target_link_libraries(Pictor PRIVATE Engine Mirfak)

# Copy the runtime DLLs of the executable's transitive dependencies (e.g.
# SDL3.dll, supplied by the renderer module) next to it, so it runs out of the
# box. This is generic: the root does not know which DLLs the modules need.
if(WIN32)
    add_custom_command(TARGET Pictor POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_RUNTIME_DLLS:Pictor>
                $<TARGET_FILE_DIR:Pictor>
        COMMAND_EXPAND_LISTS
        COMMENT "Copying runtime DLLs next to the executable"
        VERBATIM
    )
endif()

# Place the final binary in a predictable location.
set_target_properties(Pictor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)
