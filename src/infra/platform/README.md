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
* **事件流(双段模型)**: 段一 —— 后端翻译 → EventPoster 投递(线程安全)
  → 主循环 pump + drain;drain 按优先级带输出, 系统事件(生命周期/退出)
  绝不排在输入之后; 时间戳为单调时钟微秒, 序号全局递增。段二 —— drain
  视图经 `PlatformEventBus::fanout` 转投(emitDeferred)到 "Platform" 总线,
  `InfraDriver::pollFrameInput` 帧末 `flushAll` 统一放出(唯一释放点):
  * **输入类(12 种)为类型化事件**(KeyDownEvent / PointerMovedEvent / …,
    `IsInterruptible = true`)—— 按类型订阅; 具备发布资格的订阅者(UI 路由层
    经 `getEventBus()->grantPublisher<E>()` 显式取得)可消费
    (`void(const E&, bool& Consumed)`, 置位即截断后续扇出);
  * **应用/窗口/显示器/设备类为 `PlatformEvent` 整包广播**(非中断, 不重复
    出现在输入类型中);
  * 引擎/UI 经 `EventHub::acquireBusView("Platform")` 订阅(只读, 无发布/
    声明入口); 过滤掩码在队列 drain 生效, 总线订阅者只见未被过滤的事件;
  * 合成事件(模拟输入/测试注入)仍走 `IEventSource::post`, 不经总线发布;
  * 接线/拆除随 GenericApplication 生命周期(init 接线, shutdown 拆除),
    全部声明在初始化期、owner 线程完成; 引擎关闭须先于平台关闭(外部
    订阅句柄先析构, 再 removeBus)。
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
* **窗口基础能力下放**: 标题/几何/最小最大尺寸/resizable/minimizable/
  maximizable/closable/decorated/transparent/focusable/modal/moveable/
  active/visible/fullscreen 均为 GenericWindow 属性 —— 创建期经
  `WindowDescriptor`, 运行期经 `IWindowManager` / `IGenericWindow` setter。
  **行为策略在前端执行**(如 minimizable=false 拒绝最小化, closable=false
  拒绝关闭请求), **视觉由后端尽力实现**(SDL3: 边框/焦点/模态通用;
  最小化/最大化/关闭按钮仅 Windows 路径, 其余平台按能力位降级)。
  窗口级事件(on_open/on_close/on_focus/on_blur/on_resize/on_move/
  on_drop_file 等)经 `IGenericWindow::setWindowEventHandler` 回调;
  交互式拖动经 `beginInteractiveMove/updateInteractiveMove/
  endInteractiveMove`(前端实现, 与后端解耦)。
* **数据型属性与输入抓取**: 不透明度 `setOpacity`、宽高比约束
  `setAspectRatio`、窗口图标 `setWindowIcon`(RGBA8)、不规则形状
  `setWindowShape`(alpha 遮罩, 需透明窗口)、任务栏进度
  `setTaskbarProgress`;鼠标钳制/键盘独占/相对鼠标/光标矩形限制
  (`setMouseGrab/setKeyboardGrab/setRelativeMouseMode/setMouseRect`);
  命中测试区域 `setHitTestArea`(拖动区 + resize 边框带, 前端
  `hitTestWindow` 判定, SDL3 经 `SDL_SetWindowHitTest` 系统级实现);
  不激活面板/点击穿透/深色标题栏(`setNoActivate/setClickThrough/
  setDarkTitlebar`, 前端策略 + 平台尽力);窗口级事件全集含 Entered/Left/
  FullscreenChange/DpiChanged/PixelSizeChanged/SafeAreaChanged/
  KeyboardInsetsChanged 与前端合成的 Move/Resize Begin-End
  (帧末 `finalizeWindowMotion` 派发 End)。
* **子窗口归窗口管理器**: Child/Owned 关系、zorder 强制(owned=宿主+1)、
  级联销毁、缺省相对坐标(child/owned-default-position)与布局
  (children-layout: None/Flex*/Tiling*)全部由 `WindowManagerImpl` 消费 ——
  创建 Child/Owned 且 `UseDefaultPosition=true` 时按父窗口布局规则决定
  初始几何, 上层(UI 框架)只声明文件路径与关系, 不计算几何。
* **构建拆分**: PlatformCore(不链接 SDL, 可 headless 构建) + PlatformSDL3
  (唯一链接 SDL 的目标); GenericPlatform 为兼容聚合目标。

## 使用

```cpp
infra::GenericApplication App;
infra::AppInitDescriptor Desc;
Desc.Backend = infra::platform::createSdl3Backend();  // 未来换 createWin32Backend()
if (!App.initialize(std::move(Desc))) { /* App.lastError() */ }

auto &Windows = App.getWindowManager();

// 主窗口: 创建期一次性给出全部基础能力(外观/行为/子窗口布局).
infra::WindowDescriptor Main;
Main.Title = "Insight";
Main.Bounds = {0, 0, 1920, 1080};
Main.MinWidth = 640;  Main.MinHeight = 480;
Main.Minimizable = true; Main.Maximizable = true; Main.Closable = true;
Main.Decorated = true;  Main.Focusable = true;    Main.Moveable = true;
Main.ChildDefaultPosition = {0, 0};
Main.ChildrenLayout = infra::EChildrenLayout::FlexHorizontalRight;
auto MainRef = Windows.createWindow(Main);

// 运行期仍可逐项修改(GenericWindow 属性).
infra::IGenericWindow *Win = Windows.findWindow(MainRef);
Win->setTitle("Insight v2");
Win->setResizable(false);
Win->setModal(true);

// 子窗口: 声明关系即可, 位置由父窗口布局规则决定(UseDefaultPosition).
infra::WindowDescriptor Child;
Child.Parent = MainRef;
Child.Relationship = infra::EWindowRelationship::Child;
Child.Bounds = {0, 0, 400, 300};
auto ChildRef = Windows.createWindow(Child);   // 放在主窗口右侧, 高 = 主窗口高

// 窗口级事件(焦点/移动/缩放/拖放/关闭等).
Win->setWindowEventHandler([](infra::WindowEventData const &E) {
    if (E.Event == infra::EGenericWindowEvent::DropFile) { /* E.Files */ }
});

// 拖动: moveable=true 时经前端交互式拖动(抓取点/指针均为桌面坐标).
Windows.beginInteractiveMove(MainRef, GrabX, GrabY);
Windows.updateInteractiveMove(CursorX, CursorY);
Windows.endInteractiveMove();
```

## 测试

`tests/infra/PlatformWindowTests` 覆盖窗口属性往返 / 策略执行 / 交互式拖动 /
子窗口布局与级联销毁 / 窗口级事件 / 命中测试过滤 / 层级推导, 以及平台事件
总线接入(接线 / 类型化输入扇出 / 非输入整包广播 / consumed 截断 / 过滤掩码
/ 延迟释放点 / 批次顺序 / 拆除与重建)—— 全部基于 Mock 后端(链
PlatformCore), 不依赖 SDL(headless CI 可用):

```bash
cmake -S . -B build -DPICTOR_BUILD_TESTS=ON
cmake --build build --target PlatformWindowTests
./build/bin/PlatformWindowTests   # 或 ctest -R PlatformWindowTests
```

## 迁移路线(SDL3 → 原生)

1. 现在: Win/mac/Linux 全部 SDL3Backend, 前端契约冻结;
2. 阶段一: Win32Backend 按 Window → EventSource → Monitor → Services →
   Surface 顺序点亮, 每模块过"事件等价性测试"(同一脚本场景对比两后端
   归一化事件流)后切换;
3. 阶段二: CocoaBackend 同法; Linux 永久留 SDL3;
4. 阶段三: Android/iOS Backend(无泵, 事件由 Activity/AppDelegate 回调推入,
   契约已覆盖)。全程引擎代码零改动, 切换只是工厂参数。
