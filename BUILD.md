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
| `PICTOR_ENABLE_PACKAGING` | `ON` | 启用打包安装框架(install 规则 + CPack + 图标/应用名注入),见 §5 |
| `PICTOR_PACKAGE_SCRIPT` | `cmake/DefaultPacketInstall.cmake` | 打包安装策略脚本;整体替换该脚本即可切换打包方案 |
| `PICTOR_APP_NAME` | `Pictor` | 应用显示名(窗口标题/包名;可执行文件与看门狗随之改名) |
| `PICTOR_APP_VERSION` | `0.1.0` | 语义版本(CPack 包名与版本资源) |
| `PICTOR_APP_ICON` | `assets/appicon.ico` | Windows 图标(.ico);Linux 用 `assets/icons/appicon.png`,macOS 用 `appicon.icns` |
| `PICTOR_SIMD` | `ON` | Mat4 数学的 SIMD 快速路径(AVX2+FMA,x86-64) |
| `PICTOR_MEM_OVERRIDE_GLOBAL_NEW` | `ON` | 用引擎分配器替换全局 operator new/delete |
| `PICTOR_MEM_DEBUG_GUARDS` / `PICTOR_MEM_UAF_DETECTION` 等 | `OFF` | 内存调试护栏/UAF 检疫(见 `src/infra/memory/CMakeLists.txt`) |
| `PICTOR_WITH_WASM` | `ON` | 构建 WebAssembly 宿主桥接模块(`infra/wasm` + WAMR 解释器 `vmlib`);运行时需 zig 编译器(可选) |

## 5. 打包与安装(install + CPack)

全部策略集中在 `cmake/DefaultPacketInstall.cmake`(由 `PICTOR_PACKAGE_SCRIPT` 指向,
整体替换该文件即可切换打包方案)。打包默认启用,关闭用 `-DPICTOR_ENABLE_PACKAGING=OFF`。

**安装树布局**(`cmake --install` 的目标形态):

```
<prefix>/
├─ bin/       宿主 + 看门狗
├─ lib/       引擎/游戏动态库 + 第三方共享运行库(SDL3 等)
├─ assets/    内容资产(只读基线)
├─ config/    default.toml 只读模板
├─ logs/      占位目录(生产建议经配置重定向到用户目录)
├─ licenses/  项目与第三方许可证
└─ share/     (仅 Linux).desktop 与 hicolor 图标
```

### 5.1 生成安装树

```bash
# 安装到指定前缀(推荐显式指定, 避免误装到系统目录)
cmake --install build --prefix build/install

# 说明:
# * 未指定 --prefix 时用 configure 时的 CMAKE_INSTALL_PREFIX:
#   全新构建目录默认 <build>/install; 旧构建目录若缓存里已是 /usr/local,
#   可用 -DCMAKE_INSTALL_PREFIX=... 重新 configure 或始终显式传 --prefix.
# * --prefix 支持相对/绝对路径与 DESTDIR 机制, 可直接装进临时 staging 目录.
```

产物即上面的布局;`build/install/bin/<app>` 即可运行(无需构建树)。

### 5.2 出安装包

```bash
# 首选: 使用 configure 时选定的全部生成器(TGZ/ZIP 兜底 +
# NSIS(Windows)/DragNDrop(macOS)/DEB(Linux), 按本机工具可用性自动启用)
cmake --build build --target package
# 多配置生成器(Visual Studio/Xcode)需指定配置:
# cmake --build build --config Release --target package

# 或直接调 cpack, 指定生成器/输出目录(不触发全量构建, 适合已构建完的目录):
cpack --config build/CPackConfig.cmake -G TGZ -B build/packages
cpack --config build/CPackConfig.cmake -G NSIS       # Windows 安装器
cpack --config build/CPackConfig.cmake -G DragNDrop  # macOS .dmg
cpack --config build/CPackConfig.cmake -G DEB        # Linux deb

# 注意: --target package 会先构建 all(保证产物最新)再 cpack;
# 若构建目录里有单独编译不过的目标(如实验性测试), 改用上面的 cpack 直调.
# 包命名: <app>-<版本>-<系统>.<扩展名>, 例 pictor-0.1.0-Darwin.tar.gz
```

> 发行请用 Release: `cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release`
> 后重复上述步骤;Debug 产物体积大且带断言/护栏,不应对外分发。

### 5.3 安装到目标机器

| 平台 | 产物 | 安装方式 |
|---|---|---|
| Windows | `.exe`(NSIS)+ `.zip` | 运行安装器(默认装到 `Program Files/<应用名>`);或解压 zip 到任意目录(便携) |
| macOS | `.dmg` + `.tar.gz` | 打开 dmg 拖入 `/Applications`;或解压 tar.gz(目录式分发) |
| Linux | `.deb` + `.tar.gz` | `sudo dpkg -i <包>.deb`;或解压 tar.gz 到 `/opt/<应用名>` |

安装后验证(从任意工作目录、以普通用户身份,不应再依赖构建树/源码树):

```bash
build/install/bin/pictor     # 或目标机器上的安装路径
# 窗口出现、日志写入、watchdog 自动拉起即链路正常
```

### 5.4 自定义应用名 / 图标 / 版本

```bash
cmake -S . -B build \
  -DPICTOR_APP_NAME="My Game" \
  -DPICTOR_APP_VERSION=1.2.3 \
  -DPICTOR_APP_ICON=/path/to/my.ico
cmake --build build -j
cmake --install build --prefix build/install
```

- 宿主/看门狗可执行文件名、窗口标题、Vulkan 上报名、包名、Linux .desktop
  全部跟随 `PICTOR_APP_NAME`(显示名可含空格;可执行文件名经安全规范化,
  如 "My Game" → `my-game`);运行期可见元数据另经生成头
  `<build>/generated/PictorAppInfo.hpp` 注入。
- 图标按平台取源:Windows 用 `PICTOR_APP_ICON`(.ico, 打进 exe 资源);
  Linux 用 `assets/icons/appicon.png`;macOS 用 `assets/icons/appicon.icns`。
  替换后重新 configure + 构建即可。
- 布局与构建树不同(bin/lib 分离),模块加载已按可执行文件路径解析
  (`<exe>/../lib`),Windows 由宿主把 lib/ 加入 DLL 搜索路径,macOS/Linux 用
  `@loader_path`/`$ORIGIN` rpath;开发期平铺布局(`build/bin/`)不受影响。

## 6. 测试与冒烟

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

### 6.1 反射 / WebAssembly 测试

```bash
# 反射契约测试(身份/形状/Invoker/枚举/模块/serde 往返, 15 用例)
cmake --build build --target ReflectTests
build/bin/ReflectTests

# WASM 宿主桥接演示(反射 → C ABI 烘焙 → Zig 绑定生成 → WAMR 运行 → 宿主侧断言)
cmake --build build --target PictorWasmTests
build/bin/PictorWasmTests                 # 运行全部脚本
build/bin/PictorWasmTests --list-apis     # 打印烘焙出的 API 表
build/bin/PictorWasmTests --no-compile    # 跳过 zig 编译(用缓存字节码)
```

- `PictorWasmTests` 定位 zig 的顺序:命令行 `--zig <path>` > 环境变量
  `PICTOR_ZIG` > PATH > 已知安装位置;找不到编译器时回退
  `tests/wasm/script/wasm/bin/` 下随仓库提交的缓存字节码,测试仍可运行。
- 运行时它会重写 `tests/wasm/script/binding/pictor.zig`(反射烘焙产物)与
  `tests/wasm/script/build.zig`(脚本扫描产物),二者都由宿主自动生成。

## 7. 常见问题

- **`Could NOT find Threads` / 构建树损坏**:删除 `build/CMakeFiles/CMakeScratch` 后重新构建,或另建全新 build 目录。
- **非 Windows 报 "No native `dxc` found on PATH"**:安装 DXC 或传 `-DDXC_EXECUTABLE`。
- **热重载**:Debug 构建会把 `.spv` 拷贝到 `build/bin/shaders/`;`RenderSettings::ShaderDir` 指向该目录即启用(每 60 帧轮询)。
- **运行时 SDL3 动态库**:构建后自动拷贝到可执行文件旁,无需手动处理。
- **`cmake --install` 装到了 /usr/local**:旧构建目录的缓存前缀未更新,显式传
  `--prefix`,或 `cmake -S . -B build -DCMAKE_INSTALL_PREFIX=<目录>` 重配。
- **打包缺某平台生成器**:NSIS 需 `makensis`,DEB 需 `dpkg`,DragNDrop 需 `hdiutil`
  在 PATH;缺失时自动回退 TGZ/ZIP,不报错。
- **`--target package` 报某个测试目标编译失败**:package 目标会先构建 all;
  与打包无关的目标编译问题时,先只构建所需目标
  (`cmake --build build --target Pictor Engine Game`),再直接 `cpack --config ...` 出包。
- **资产找不到(非安装根目录启动)**:资产定位当前按工作目录解析,从安装根
  (`cd <prefix> && bin/<app>`)或含 `assets/` 的目录启动;exe 相对定位改造见
  `PathService` 计划。
