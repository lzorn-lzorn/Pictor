# Pictor — Vulkan 渲染引擎演示(实机场景: Sponza)

一个基于 **Vulkan 1.0** 的引擎示例: SDL3 窗口 + Vulkan surface,实装
[Crytek Sponza](assets/models/sponza.obj) 静态场景(OBJ+MTL 资产管线导入 +
材质/贴图), 太阳东升西落(时间系统驱动全局光照)、可调降雨(实例化雨丝
RainPass)、第一人称漫游相机, UI 全部由 JSON 描述文件驱动
(开始界面 → 左上角环境控制面板)。

## 功能

- **Sponza 场景**: `assets/models/sponza.obj/.mtl` + `assets/textures/` 贴图;
  资产经 `infra/asset` 管线导入(OBJ 按 usemtl 材质分组 → MTL 材质库),
  `mirfak` 装配(网格共享池 + sponza 材质着色器 + 贴图名字惰性绑定);
- **时间系统**: 时间滑块 / 自动流动控制太阳方位与高度 → 方向光颜色·强度、
  环境光、天空、雾昼夜插值;
- **天气**: 降雨开关 + 雨量滑块(RainComponent + 渲染线程雨滴模拟 +
  rain 着色器实例化雨丝, alpha 混合、深度只读);
- **相机**: WASD/QE 移动 + 右键旋转 + Shift 加速(infra 键位掩码透传);
- **UI(JSON 驱动)**: `assets/ui/start_menu.json`(开始界面)、
  `assets/ui/hud_panel.json`(左上控制面板; 事件经 UIHandlerRegistry 按
  名字串接线, 无硬编码控件树)。

## 着色器

着色器为 HLSL,构建期经 DXC 编译为 SPIR-V 并嵌入 C++ 头:
- `src/mirfak/shaders/hlsl/sponza.*.hlsl` —— 自原 Sponza GLSL
  (`assets/shaders/Texture*.glsl`)翻译,叠加引擎光照(太阳/环境光)、
  法线/遮罩贴图扩展; GLSL 源已删除;
- `src/mirfak/shaders/hlsl/rain.*.hlsl` —— 降雨实例化雨丝;
- 其余内建着色器见 `src/mirfak/shaders/hlsl/`;清单由构建期 ShaderReflect
  从 SPIR-V 反射生成(含材质纹理参数)。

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
CMakeLists.txt                    # 根构建脚本: 接线 infra / engine / game 模块与可执行文件
cmake/MirfakShaders.cmake         # mirfak 着色器: HLSL → SPIR-V → 头嵌入 + 清单反射
assets/                           # 资产: models(Sponza OBJ+MTL)/ textures / ui(JSON) / shaders
src/infra/                        # Infra 基础模块(与 engine / game 平级, namespace infra)
  asset/                          #   资产管线: PAS1 信封 / OBJ+MTL 翻译器 / Mesh·Scene·Mtl IR
  platform/                       #   平台抽象: 窗口 / 事件 / EKey 键位词汇
  rhi/                            #   RHI(Vulkan 后端, namespace pictor::rhi)
src/mirfak/                       # 渲染模块(namespace pictor::mirfak; 依赖契约: 仅 infra)
  core/                           #   渲染服务门面 / 帧包 / 上传 / 场景纹理注册表
  scene/                          #   场景组件 / 网格注册表 / 资产桥接 / 静态场景装配
  material/                       #   材质模板·实例 / 绑定(UBO+纹理, 名字惰性绑定)
  render/                         #   帧图编排(RDG Pass: 阴影/几何/雨/后处理/UI)
src/engine/                       # 引擎外壳(模块系统 / 渲染器子系统 / UI 子系统)
src/game/                         # 游戏模块: Sponza 场景 / 时间系统 / 天气 / 相机 / UI 状态机
external/                         # 第三方: SDL3 / KTX / FreeType / ...(子模块)
```

分层: `infra`(通用基础: 资产管线、平台、RHI)→ `mirfak`(渲染: 只依赖 infra)→
`engine`(引擎外壳: 子系统编排)→ `game`(游戏逻辑: 场景数据与玩法, 经 mirfak
公共 API 交互, 不触碰 RHI)。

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
