# PictorWasmTests — infra/wasm WebAssembly 宿主桥接演示/契约测试.
#
# 覆盖: 反射引导 → 自由函数模块注册 → WasmHostAbi 烘焙(反射 → C ABI) →
# Zig 绑定生成 → zig 编译脚本 → WAMR 运行 → 宿主侧副作用断言。
# 依赖: external/wasm-micro-runtime(vmlib)与 zig 编译器(可选; 缺失时
# 回退 script/wasm/bin 下随仓库提交的缓存字节码)。
add_executable(PictorWasmTests
    PictorWasmTests.cpp
)
target_include_directories(PictorWasmTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(PictorWasmTests PRIVATE Infra InfraWasm)
target_compile_features(PictorWasmTests PRIVATE cxx_std_23)

# 脚本目录绝对路径: 测试从任意工作目录运行都能定位 script/(bindings/字节码缓存)
target_compile_definitions(PictorWasmTests
    PRIVATE PICTOR_WASM_SCRIPT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/script")

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(PictorWasmTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(PictorWasmTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
    # getenv 仅用于定位 zig 编译器(WasmRuntime.hpp), 不处理用户输入
    target_compile_definitions(PictorWasmTests PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(PictorWasmTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME PictorWasmTests COMMAND PictorWasmTests)
