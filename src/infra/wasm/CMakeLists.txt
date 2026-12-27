# InfraWasm — WebAssembly 宿主桥接模块(header-only)+ WAMR 运行时静态库。
#
#   WasmHost.hpp    : infra::reflect → WAMR C ABI 烘焙器(数据驱动调用桥 +
#                     句柄表 + extern "C" thunk + Zig 绑定文本生成)。
#   WasmRuntime.hpp : WAMR 运行时封装(load/instantiate/_start/拆解)与
#                     Zig 工具链(定位 zig / zig build / 生成 build.zig)。
#
#   WAMR(external/wasm-micro-runtime)以子目录引入, 只构建解释器核心
#   (vmlib): 关闭 AOT/JIT/快速解释器/WASI/libc-builtin, 开启 SIMD 与
#   ref-types(与 Zig wasm32-freestanding 输出兼容)。
#
#   本模块为 header-only, 不参与 Infra 聚合归档; 需要 WASM 的目标直接
#   PUBLIC 链接 InfraWasm 即可获得头路径与 vmlib。
add_library(InfraWasm INTERFACE)

# 对外头路径: 消费者以 <infra/wasm/WasmHost.hpp> 形式包含
target_include_directories(InfraWasm INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/..)

# WAMR 解释器核心(仅 vmlib; 顶层 CMakeLists 还会定义 iwasm 等目标, 但
# 未被依赖的目标在 Ninja/Make 下不会实际编译)
set(WAMR_BUILD_INTERP 1 CACHE BOOL "" FORCE)
set(WAMR_BUILD_AOT 0 CACHE BOOL "" FORCE)
set(WAMR_BUILD_JIT 0 CACHE BOOL "" FORCE)
set(WAMR_BUILD_FAST_JIT 0 CACHE BOOL "" FORCE)
# SIMD 需要 FAST_INTERP(classic interp 不支持 SIMD, unsupported_combination 校验)
set(WAMR_BUILD_FAST_INTERP 1 CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIBC_BUILTIN 0 CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIBC_WASI 0 CACHE BOOL "" FORCE)
set(WAMR_BUILD_MULTI_MODULE 0 CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_PTHREAD 0 CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_THREADS 0 CACHE BOOL "" FORCE)
set(WAMR_BUILD_SIMD 1 CACHE BOOL "" FORCE)
set(WAMR_BUILD_REF_TYPES 1 CACHE BOOL "" FORCE)
set(WAMR_BUILD_MINI_LOADER 0 CACHE BOOL "" FORCE)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../external/wasm-micro-runtime
                 wamr-build
                 EXCLUDE_FROM_ALL)

target_link_libraries(InfraWasm INTERFACE vmlib)
target_compile_features(InfraWasm INTERFACE cxx_std_23)

# MSVC: 静态消费 vmlib —— WAMR 默认按 DLL 消费声明运行时 API
# (wasm_export.h 在 _MSC_BUILD 下退化为 dllimport); 静态链接时显式置空,
# vmlib 源与消费者两侧同时生效。
if(MSVC)
    target_compile_definitions(vmlib PRIVATE WASM_RUNTIME_API_EXTERN=)
    target_compile_definitions(InfraWasm INTERFACE WASM_RUNTIME_API_EXTERN=)
endif()

# 反射注册宏(Reflect.hpp)使用 __VA_OPT__, 与 serde 相同的预处理器要求
if(MSVC)
    target_compile_options(InfraWasm INTERFACE /Zc:preprocessor)
endif()
