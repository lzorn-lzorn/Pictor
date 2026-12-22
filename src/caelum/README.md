# Caelum

Caelum 是项目使用的 UI 框架, 其依赖于 infra 中提供的 `GenericPlatform` 族能力:

* `InfraMath` — 数学类型(Vec2f / Color 等);
* `InfraString` — 字符串与 Unicode 转码(UTF-8 → UTF-32 等);
* `PlatformFont` — 字体低层封装(`infra/platform/font`):
  * `IFontManager` / `IFontProvider` — 系统字体发现(枚举/匹配/回退链);
  * `FontTextBackend` — 字体文件解析 / 整形(HarfBuzz)/ 光栅化(FreeType)/
    排版(换行/光标簇).

## 目录结构(按语义划分, 不按文件类型)

* `widgets/` — 控件实现(Widget/Button/CanvasPanel/FlexibleBox/ImageWidget/
  Panel/TextWidget + UIWidgetRegistry/UIFieldTable), .hpp 与 .cpp 同目录;
* `layout/` — 布局(WidgetGeometry/Layout/Slot/FlexibleLayout);
* 根目录 — 框架公共层(DrawList/PaintContext/Dispatcher/Root/路由/多窗口/
  字体服务等对外头);
* `impl/` — 根目录对外头的内部实现(.cpp 与 DestroyQueue)。

所有类型/文件统一 `UI` 前缀大写(UIWindow/UILoader/UITypes…), 命名遵循
`docs/devnote.md`; 对外 include 一律 `<caelum/...>` 前缀(控件经
`<caelum/widgets/...>`, 布局经 `<caelum/layout/...>`)。

## Feature

## 文本子系统

* `FontService`(单例)— 字形图集页(1024² RGBA8, 经 `IUIRenderer` 上传)+
  按 (字体, 字形, 像素字号) 的缓存; 低层排版经 infra `FontTextBackend`;
* `TextLayout` — 排好的字形四边形 / 度量 / 光标簇(命中测试与光标吸附);
* `TextLayoutEngine` — 文本控件持有的惰性重建引擎(描述变化才重新排版);
* `TextWidget` — 文本控件(文字/字体路径/颜色/字号/像素缩放/最大行宽);
* `PaintContext::drawTextLayout` — 文本绘制(灰度字形按调制色, 彩色字形直通).

## UI 描述文件

窗口文件 = 一个 json = 一个窗口的完整描述, 顶层三字段:

```json
{ "version": 1, "schema": {...窗口元数据}, "root": {...控件树} }
```

* `version` 数值格式版本(缺省按 1, 未知告警降级);
* `schema` 窗口描述(标题/几何/Z 序/焦点策略/音频配置/子窗口声明/事件
  处理器 id), 字段表见 `impl/UIWindowLoader.cpp` 的 `UIWindowSchemaFields`,
  枚举名字串(PascalCase)与事件名(snake_case `on_*`)必须与代码名称表一致
  —— 反射按名字串建对象、调处理器;
* `root` 复用 UILoader 的控件树格式(类型名见 UIWidgetRegistry)。

跨窗口信息(窗口注册表/路由表/快捷键/音频总线)集中在工作区清单文件,
  顶层 `"kind": "manifest"` 与窗口文件区分(UIManifest)。

## 多窗口 / 焦点 / 路由子系统(补充方案)

* `UIWindow` / `UIWindowManager` — 窗口注册表(key 决议 §1.3)、生命周期
  状态机(Created→Shown⇄Hidden/Minimized/Maximized→Closing→Closed)、
  Z 序三元组 (Layer, ZOrder, CreateSeq)、子窗口/持有窗口级联、独占
  最小化恢复、会话布局缓存;
* `UIHandlerRegistry` — 窗口/控件/命令处理器按名字串注册与反射调用
  (on_close 返回 false 阻止关闭; on_audio_focus_loss 返回 false 阻止默认
  暂停); 控件级 `events` 由 Dispatcher 在虚拟钩子未消费后调用;
* `UIApplication` — 门面: 跨窗口命中(窗口级 (Layer, ZOrder, CreateSeq)
  命中测试)、全局激活仲裁(Always/Auto/Never + 同帧冲突顺序)、键盘路由
  (活跃窗口 → 未消费按键 → 快捷键表)、内置命令(window.*/route.*/
  media.*/focus.*/app.quit)、窗口拖动(moveable);
* `UIRouter` — 路由表("/settings/:tab" 参数段 / "*rest" 通配)、最长前缀
  优先、参数注入、历史栈 back/forward、深链 caelum://path?query;
* `UIMediaRouter` — 音频总线树(音量级联, 仲裁域 = 总线):
  Concurrent/Auto/DuckOthers/Exclusive 四策略 + priority 仲裁、全屏组
  互斥、媒体键目标路由;
* `UIWindowBus` — publish(topic) 广播 + send(key/group/tag/broadcast)
  定向投递; 内置 topic window.opened/closed/focused/route.changed 等;
* `UIShortcutManager` — "Ctrl+Shift+O" 键串解析, scope 优先级
  Widget > Window > Workspace > Global, 同 scope 同键位注册即拒绝;
* `UIManifest` — 清单解析(kind=manifest): workspace/startup_windows/
  windows/routes/shortcuts/buses。

测试: `tests/caelum`(CaelumTests, 28 用例, 含绘制内核/分段缓存回归,
需 -DPICTOR_BUILD_TESTS=ON)。

## UI控件属性注册

## 反射流程
