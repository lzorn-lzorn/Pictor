# Pictor 构建指南

> 面向使用者的简要构建说明;架构与设计见 `docs/` 与 `README.md`。

## 1. 依赖

| 依赖 | 说明 |
|---|---|
| CMake ≥ 3.28 | 必须 |
| C++23 编译器 | MSVC 19.34+(VS 2022 17.4+),或同级 Clang/GCC |
| Vulkan 头文件 | CMake `FetchContent` 自动拉取(锁定 `vulkan-sdk-1.4.350.0`),无需安装 SDK |
| DXC(DirectX Shader Compiler) | 着色器编译必需,解析顺序见 §3 |
| Vulkan 运行时 | 显卡驱动自带(Windows);macOS 需 MoltenVK |
| SDL3 / KTX / FreeType / HarfBuzz / libwebp 等 | 已随仓库放在 `external/`,无需安装 |

> 首次 configure 需要联网(拉取 Vulkan-Headers,Windows 上还会下载 DXC);
> 之后缓存于 `build/_deps/` 与 `build/_dxc/`,可离线重建。

## 2. 快速构建

```bash
# 通用(单配置生成器,如 Ninja / Unix Makefiles)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j

# Windows + Visual Studio 2022(多配置生成器)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug

# macOS / Linux(经 Homebrew 安装 dxc)
brew install directx-shader-compiler   # 或 -DDXC_EXECUTABLE=/path/to/dxc
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
```

构建产物在 `build/bin/`(多配置生成器为 `build/bin/<Config>/`):
`Pictor`(宿主)+ `Engine`/`Game` 模块(动态库)+ `PictorWatchdog` + 测试目标。

## 3. DXC 解析顺序

1. `-DDXC_EXECUTABLE=/path/to/dxc`(显式指定);
2. 非 Windows:环境变量 `VULKAN_SDK` 下的 `Bin/dxc`(已装 SDK 则离线可用);
3. 非 Windows:PATH 中的 `dxc`(`brew install directx-shader-compiler`);
4. Windows:configure 期自动下载锁定版本 `v1.9.2609`(SHA256 校验)到 `build/_dxc/`。

着色器为 HLSL,构建期经 DXC 编译为 SPIR-V 并嵌入 C++ 头(改动 `.hlsl` 触发自动重编)。

## 4. 常用 CMake 选项

| 选项 | 默认 | 说明 |
|---|---|---|
| `PICTOR_WITH_ENGINE` | `ON` | `ON` = 宿主经 Engine 模块拉起 Game;`OFF` = 宿主直接加载 Game(游戏内嵌基础模块) |
| `PICTOR_BUILD_TESTS` | `OFF` | 构建测试目标(EXCLUDE_FROM_ALL,需显式指定 target) |
| `PICTOR_CUSTOM_MAIN` | `OFF` | `ON` 时宿主使用使用者提供的 main,需配 `PICTOR_MAIN_SOURCE`(见 `docs/自定义宿主main.md`) |
| `PICTOR_BUILD_HOST` | `ON` | 作为外部项目经 `add_subdirectory` 消费时置 `OFF` |
| `PICTOR_SIMD` | `ON` | Mat4 数学的 SIMD 快速路径(AVX2+FMA,x86-64) |
| `PICTOR_MEM_OVERRIDE_GLOBAL_NEW` | `ON` | 用引擎分配器替换全局 operator new/delete |
| `PICTOR_MEM_DEBUG_GUARDS` / `PICTOR_MEM_UAF_DETECTION` 等 | `OFF` | 内存调试护栏/UAF 检疫(见 `src/infra/memory/CMakeLists.txt`) |

## 5. 测试与冒烟

```bash
# 构建测试目标(需 -DPICTOR_BUILD_TESTS=ON)
cmake --build build --target MirfakTests MirfakOfflineDemo

# 渲染侧单元测试(命令流/BVH/剔除/材质打包/离屏 sink,纯 CPU)
build/bin/MirfakTests

# 离线端到端冒烟(headless 渲染两帧 → 读回断言 → 输出 PPM)
build/bin/MirfakOfflineDemo [输出.ppm] [--shadow] [--bloom] [--lights N]
```

- `MirfakOfflineDemo` 输出"非清屏像素占比",断言 ≥5%(证明 GPU 真实绘制);
  `--shadow/--bloom/--lights` 分别验证阴影、后处理与前向+聚类点光路径。
- 真窗口运行:`build/bin/Pictor`(需桌面环境;watchdog 会自动拉起守护)。

## 6. 常见问题

- **`Could NOT find Threads` / 构建树损坏**:删除 `build/CMakeFiles/CMakeScratch` 后重新构建,或另建全新 build 目录。
- **非 Windows 报 "No native `dxc` found on PATH"**:安装 DXC 或传 `-DDXC_EXECUTABLE`。
- **热重载**:Debug 构建会把 `.spv` 拷贝到 `build/bin/shaders/`;`RenderSettings::ShaderDir` 指向该目录即启用(每 60 帧轮询)。
- **运行时 SDL3 动态库**:构建后自动拷贝到可执行文件旁,无需手动处理。
