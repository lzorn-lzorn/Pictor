# Hello Vulkan

一个基于 **Vulkan 1.0** 的最小示例：使用 `external/SDL`（SDL3）创建窗口和
Vulkan surface，绘制一个彩色三角形。

## 依赖

- **Vulkan 头文件**：由 CMake `FetchContent` 自动拉取 `KhronosGroup/Vulkan-Headers`
  （锁定 tag `vulkan-sdk-1.4.350.0`），无需安装 Vulkan SDK。
- **DXC**（DirectX Shader Compiler）：由 CMake 自动下载预编译包（锁定
  `v1.9.2609` + SHA256），无需安装。
- SDL3：已随仓库放在 `external/SDL`，无需额外安装。
- CMake ≥ 3.28 与一个 C++23 编译器（MSVC 19.34+ / VS 2022 17.4+，或同等级的 Clang/GCC）。
- 一个支持 Vulkan 的 GPU 及其驱动（运行期由 `vk::raii` 动态加载 `vulkan-1.dll`，来自显卡驱动）。

> 首次 configure 需要联网拉取 Vulkan-Headers 和 DXC（下载到 `build/_deps/` 与
> `build/_dxc/`），之后会被缓存，可离线重建。

## 构建

项目只构建 **Debug / Release** 两个构建配置，直接编译 `src/main.cpp`（入口驱动
`pictor::Engine` 完成启动 / 帧循环 / 关闭），**不构建任何测试目标**。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
cmake --build build --config Release
```

也可以用 Ninja + MSVC 工具链（在 `vcvars64.bat` 环境中），或直接用 CLion
打开仓库根目录让 CMake 自动识别生成器。

## 运行

```powershell
.\build\bin\Pictor.exe          # Ninja / 单配置生成器
.\build\bin\Release\Pictor.exe  # Visual Studio 多配置生成器
```

构建过程会把 `SDL3.dll` 拷贝到可执行文件旁边。着色器用 **HLSL** 编写，在构建时
由 **DXC**（`-spirv -T vs_6_0 / ps_6_0`）编译成 SPIR-V，再内嵌为 C++ 头文件
（`generated/shaders/*_spv.h`），因此运行时不需要额外的着色器文件。

## 结构

```
CMakeLists.txt                    # 根构建脚本：接线 infra / engine / game 模块与可执行文件
cmake/spv_to_header.cmake         # 将 SPIR-V 二进制转为 C++ 头文件
shaders/triangle.vert.hlsl        # 顶点着色器（HLSL，DXC 编译为 SPIR-V）
shaders/triangle.frag.hlsl        # 片元着色器（HLSL，DXC 编译为 SPIR-V）
src/main.cpp                      # 入口：启动 Engine，驱动帧循环（Engine 拉起 Game 待实现）
src/infra/                        # Infra 基础模块（与 engine / game 平级，namespace infra）
  CMakeLists.txt                  #   各子模块静态库 + Infra INTERFACE 汇总库
  common/ math/ containers/       #   基础类型 / 数学 / 容器
  memory/ task/ serde/ tracer/    #   内存分配器 / 任务系统 / 序列化 / 追踪
  event/ string/ reflect/         #   事件系统 / 字符串 / 反射
src/engine/                       # Engine 模块（namespace pictor）
  Engine.hpp / Engine.cpp         #   引擎外壳（单例）：启动 / 帧 / 关闭
  initializer/                    #   初始化编排器（Initializer + EngineSubsystem 接口）
  platform/                       #   GenericPlatform 平台抽象（header-only）
  renderer/                       #   Renderer 渲染模块（自包含 SDL3/Vulkan/DXC/着色器）
  rhi/                            #   Rhi 库（Vulkan 后端）
src/game/                         # Game 游戏模块（与 infra / engine 平级，暂未接入 Engine）
  MyGame.hpp / MyGame.cpp
external/SDL                      # 第三方 SDL3 源码
```

## 代码组织与命名规范

- **不使用 C++20 模块**：全部用传统头文件 + `#include`；Vulkan 通过
  `#include <vulkan/vulkan.hpp>` 和 `<vulkan/vulkan_raii.hpp>` 使用 vulkan-hpp
  （`vk::` / `vk::raii`），不使用 C 的 `Vk*` API。
- **模块分层**：`infra` / `engine` / `game` 三个平级模块；`infra`（namespace
  `infra`）是标准库基础工具；`engine`（namespace `pictor`）包含引擎外壳
  （`Engine`）、初始化编排器（`Initializer`）、渲染模块（`Renderer` + `Rhi`）与
  `GenericPlatform`；`game` 暂未接入 `Engine` 的拉起流程。初始化流程：
  `Main.cpp` 启动 `Engine` →（待实现）`Engine` 拉起 `Game`。
- 命名规范：
  - 函数名：动词开头 + 小驼峰（`drawFrame`、`createInstance`、`getFrameCount`）。
  - bool 变量：一般疑问词 + 大驼峰（`IsQuit`、`IsFramebufferResized`、`AreExtensionsSupported`）。
  - 类名与变量名：大驼峰（`Renderer`、`Rhi`、`QueueFamilyIndices`、`Window`）。
  - 接口：`I` 前缀（`IGenericPlatform`）。
  - 枚举：`E` 前缀。

## 关于 Vulkan 1.0

- `vk::ApplicationInfo::apiVersion` 设为 `vk::ApiVersion10`（即 1.0）。
- 交换链通过 1.0 时代的 `VK_KHR_swapchain` 设备扩展获取。
- 未使用任何 1.1+ 的 API 或功能位，仅依赖 SDL 返回的 `VK_KHR_surface` /
  平台 surface 实例扩展。
