# infra/platform — GenericApplication 平台抽象

平台抽象层: 引擎核心与操作系统之间的唯一接口。前端平台无关、唯一一份;
后端可插拔, 换平台 = 换后端实例, 引擎代码零改动。

## 架构

```
引擎核心(RHI / Input / Lifecycle / UI...)
   │  只依赖 infra/platform 公共头; 公共头零平台头泄漏(CI 可校验编译命令)
   ▼
GenericApplication 前端(平台无关, 唯一一份)
  ├─ Window        窗口本体(多窗口 / 全屏 / 安全区 / 原生句柄)
  ├─ Monitor       显示器(多屏枚举 / DPI / 显示模式 / 热插拔对账)
  ├─ EventSource   消息泵 + 统一事件队列(优先级分带, 应用>窗口>输入>设备)
  ├─ Surface       呈现面(RHI 交接: 平台只给句柄 + 呈现时机)
  ├─ Services      剪贴板 / IME / 光标
  └─ Font          系统字体发现(枚举 / 匹配 / 语言回退链; 见 font/)
   │  IApplicationBackend(原生原语接口)
   ▼
SDL3Backend(当前 Win/mac/Linux) · NullBackend(headless CI) · MockBackend(测试)
未来的 Win32Backend / CocoaBackend / AndroidBackend / IOSBackend
```

## 关键设计

* **前端/后端分离**: 前端负责句柄表(代际防 ABA)、事件队列、参数校验、
  显示器对账、能力缓存; 后端只做原生调用 + 原生事件翻译, 平台头被关在
  `backends/*/`.cpp 中。
* **事件流**: 后端翻译 → EventPoster 投递(线程安全) → 主循环 pump + drain。
  drain 按优先级带输出, 系统事件(生命周期/退出)绝不排在输入之后;
  时间戳为单调时钟微秒, 序号全局递增。
* **坐标约定**: 引擎统一使用逻辑点(DIP); 窗口事件用窗口本地坐标, 显示器
  用虚拟桌面坐标; 物理像素换算由后端在 dpiScale 处完成。
* **原生句柄**: `NativeWindowHandle` 按后端标签解释, RHI 据此创建 surface:

  | 平台 | Backend 标签 | Handle 语义 |
  |---|---|---|
  | Windows | Win32 | HWND(VK_KHR_win32_surface) |
  | macOS | Cocoa | CAMetalLayer(VK_EXT_metal_surface; SDL3 底座经 SDL_Metal_CreateView 附加 Metal 视图, 生命周期随窗口) |
  | Android | Android | ANativeWindow |
  | Linux | X11 / Wayland | 窗口号 / wl_surface(RHI 暂未支持, 句柄留空走报错路径) |
* **安全区**: `SafeAreaInsets`(静态几何)与 `KeyboardInsets`(软键盘动态遮挡)
  分离, 查询 + 事件双通道; 桌面端恒零, 移动端由 SDL_GetWindowSafeArea /
  原生 WindowInsets 上报。
* **系统字体**: `font/` 子模块分两块 —— ① 字体发现(IFontManager): 枚举 /
  匹配(含系统回退)/ 语言回退链 / 变更事件(FontDatabaseChanged), 与窗口
  后端解耦: macOS 由 CoreTextFontProvider(CoreText 纯 C API, 无窗口依赖)
  提供, 其余平台暂为 Null 占位(能力标志 false, 引擎降级为"仅随包字体"),
  DirectWrite / fontconfig 提供者待补; ② 字体文本后端(FontTextBackend):
  字体文件解析 / 整形(HarfBuzz)/ 光栅化(FreeType)/ 排版, 平台头不出公共头,
  供 UI 框架(caelum FontService)与引擎文字子系统复用.
* **时间原语**: `time/` 子模块提供六个纯函数(取值 get- 前缀, 执行 do- 前缀):
  `getMonotonicMicroseconds`(游戏时间唯一来源, 与事件 Stamp 同基准)/
  `getWallClockMicroseconds`(存档/日志)/ `doSleepUntil` + `doSleepFor`
  (绝对 deadline 语义, Windows 用高精度 waitable timer 绕开 15.6ms 粒度)/
  `getThreadCpuMicroseconds`(profiler"在跑 vs 在等")/ `getCpuCycles`(微基准)。
  tick 结构与游戏计时器属引擎层, 不在平台层。
* **错误模型**: 跨后端边界不抛异常, 失败以 EStatus + lastError() 表达;
  未初始化访问返回 NotInitialized 而非崩溃。
* **构建拆分**: PlatformCore(不链接 SDL, 可 headless 构建) + PlatformSDL3
  (唯一链接 SDL 的目标); GenericPlatform 为兼容聚合目标。

## 使用

```cpp
infra::GenericApplication App;
infra::AppInitDescriptor Desc;
Desc.Backend = infra::platform::createSdl3Backend();  // 未来换 createWin32Backend()
if (!App.init(std::move(Desc))) { /* App.lastError() */ }

auto &Windows = App.getWindowManager();
auto &Events  = App.getEventSource();
auto Window   = Windows.createWindow(WindowDescriptor{});
// RHI: Windows.getNativeHandle(Window) → 按 Backend 标签解释 Handle

while (Running) {
    Events.pump(infra::EPumpPolicy::Poll);
    for (infra::PlatformEvent const &Event : Events.drain()) { /* ... */ }
}
App.shutdown();
```

## 测试

`tests/platform/` 覆盖事件队列(分带/过滤/序号/多线程)、窗口生命周期与
句柄失效、显示器热插拔对账、呈现面交接、headless 行为 —— 全部基于
Null/Mock 后端, 不依赖 SDL(headless CI 可用):

```bash
cmake -S . -B build -DPICTOR_BUILD_TESTS=ON
cmake --build build
./build/tests/InfraTests test --filter=Platform
```

## 迁移路线(SDL3 → 原生)

1. 现在: Win/mac/Linux 全部 SDL3Backend, 前端契约冻结;
2. 阶段一: Win32Backend 按 Window → EventSource → Monitor → Services →
   Surface 顺序点亮, 每模块过"事件等价性测试"(同一脚本场景对比两后端
   归一化事件流)后切换;
3. 阶段二: CocoaBackend 同法; Linux 永久留 SDL3;
4. 阶段三: Android/iOS Backend(无泵, 事件由 Activity/AppDelegate 回调推入,
   契约已覆盖)。全程引擎代码零改动, 切换只是工厂参数。
