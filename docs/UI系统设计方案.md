# Pictor UI 系统设计方案

> 面向现代游戏引擎的完整 UI 系统规格。综合业界实践(UE Slate/UMG + CommonUI、
> Unity UI Toolkit、WPF 路由事件与命令、Web Flexbox、NoesisGUI/RmlUi 的经验教训)
> 与仓库既有实现(`__ui` 控件内核、infra 的 serde/reflect/event/platform、
> 渲染器/RHI),给出每个子系统的**语义规格 + 关键接口 + 既有落点 + 性能合同**。
> 本方案是设计的完整规格,不是对任何既有代码的翻版;既有实现是地基,方案决定
> 盖成什么样。
>
> 标注惯例:`[已有]` = 仓库已有实现可用 · `[待建]` = 按本规格实现 ·
> `[预留]` = 接口先行、行为后置。里程碑 M1–M6 见 §18。

---

## 0. 设计目标与原则

**目标**:一套先满足桌面应用、再满足游戏内 UI 的保留模式 UI 系统——控件树
与具体序列化格式无关(JSON 作者格式 / 二进制发布格式,§7);窗口与输入完全
建立在 GenericApplication 之上(§6);渲染经适配层交给渲染器(§4);事件路由
语义清晰、可测试、可回放(§5)。

**设计原则**(与引擎纪律一致,每条机制必须有具名用例):
组件化与依赖向下 · 公共头三禁(无第三方类型/无实现字段/不 include private)·
顺序用结构表达、不引入数值优先级 · 数据禁锢(UI 整体禁锢主线程)·
稳态零分配 · 协议靠机器执法(schema 校验/依赖检查/黄金测试)。

**四条期望的落点**:

| 期望 | 章节 |
|---|---|
| 控件树序列化为二进制,表达可读可改,代码结构与格式无关 | §2(对象模型)、§7(序列化) |
| 首先是 UI 系统,可构建桌面应用 | §6(桌面集成)、§11(文本)、§12(无障碍)、§16(控件目录) |
| 窗口基于 GenericPlatform,渲染另算 | §6(平台接合)、§4(渲染适配) |
| 清晰的事件处理机制 | §5(事件系统) |

---

## 1. 总体架构

### 1.1 能力全景

| 能力域 | 桌面应用 | 游戏内 UI | 阶段 |
|---|---|---|---|
| 多窗口、混合 DPI、IME、剪贴板、撤销重做 | 核心 | 有 | M2–M3 |
| 键鼠、触摸(合成)、手柄导航 | 键鼠 | 全量 | M2 / M6 |
| 动画、主题、样式热重载 | 核心 | 核心 | M5 |
| 数据绑定、本地化(RTL 预留) | 核心 | 核心 | M5 |
| 虚拟化列表、增量绘制、稳态零提交 | 工具性能 | HUD 预算 | M3 / M2 |
| 无障碍(读屏树) | 可信度门槛 | — | 接口 M1,桥接 M5+ |
| 世界空间 UI、渲染到纹理 | — | [预留] | M6+ |
| UI 编辑器、运行时调试、录制回放 | 自举验收 | 调试 | M6 |

### 1.2 模块划分与依赖

```
src/ui/
  public/pictor/ui/         唯一对外面:纯接口 + 纯数据类型
    UIApplication.h         UI 门面(生命周期/每窗口根)
    Widget.h                控件基类与树(§2)
    UITypes.h               UIId / EVisibility / 几何 / 枚举
    UIEvent.h               路由事件词汇(§5.2)
    UIDispatcher.h          路由层(§5)
    UIStyle.h               样式表(§8)
    UIAnimation.h           动画(§9)
    UIBinding.h             绑定(§10)
    UIAction.h              动作系统(§5.6)
    UIAccessibility.h       无障碍导出(§12)
    UICanvasItem.h          提交渲染器的图元批次(§4.1)
  private/                  实现(布局/命中/焦点/序列化/各控件内部)
  toolkit/                  标准控件集(§16 目录)
  CMakeLists.txt            Pictor::Ui / Pictor::UIToolkit
  module.json
```

依赖方向(全部向下,同层不互含):

```
ui-toolkit ─▶ ui-core ─┬▶ platform(公共头)  窗口/事件/服务/字体发现
                       ├▶ text(公共头)      整形与度量(§11)
                       ├▶ renderer(公共类型) CanvasItem(§4.1)
                       ├▶ core              事件总线/资产注册表
                       └▶ infra             serde/reflect/containers/string
```

运行期接线:显式注入为默认(UIApplication 构造注入 `IGenericApplication&`
与渲染适配);可选依赖走服务注册表(无障碍后端、调试器、热重载)。

```json
{
  "name": "Pictor.Ui",
  "apiVersion": 1,
  "dependencies": ["Pictor.Core", "Pictor.Platform", "Pictor.Text", "Pictor.Infra"],
  "provides": ["IUiService"],
  "emits": ["UIElementClicked", "UIValueChanged"],
  "assetTypes": ["uiwidget", "uistyle", "uifont", "uiloc"]
}
```

### 1.3 既有实现落点(方案 ↔ 仓库)

| 本方案 | 既有基础 |
|---|---|
| §2 控件树 | `__ui`:Widget/Slot 家族、失效位标记、测量/排布/绘制虚函数、命中测试 |
| §3 布局 | `__ui`:锚点布局(16 预设+轴心+旋转)、Flex 引擎、CanvasSlot Z 序 |
| §4 绘制 | `__ui`:PaintContext 全图元、UIDrawList 批次、IUIRenderer(保留模式 ReuseBuffers);引擎侧 RHI/Renderer 待实现适配 |
| §5 事件 | infra:PlatformEvent 统一词汇(优先级分带)、EventBus(consumed/seq);`__ui` 控件级回调;路由层待建 |
| §7 序列化 | infra:SerdeADT + SerdeEngine(JSON/TOML/INI 已实现、Binary 已声明)、SerdeServer、Reflect(REFLECT_* 宏/注册表) |
| §11 文本 | `__ui` FontService:FreeType+HarfBuzz、回退链、图集页、换行、彩色 emoji;infra:IFontManager(系统字体发现) |

### 1.4 关键决策总览(完整论证见 §17)

| # | 决策 | 一句话理由 |
|---|---|---|
| D1 | 保留模式控件树;即时模式只作调试层 | 序列化/样式/绑定/无障碍都需要稳定对象模型 |
| D2 | 布局 = 盒子模型 + Flex 子集 + 锚点,不做完整 CSS | 语义子集 + 编译进样式缓存,量级匹配游戏 UI |
| D3 | 二进制 = 自研反射驱动引擎(SerdeBinaryEngine) | 与 JSON 同一协议两个编码,复用 Reflect 单源事实 |
| D4 | 文本 = FreeType + HarfBuzz | 行业标准组合,许可证友好 |
| D5 | 路由 = 目标→冒泡 + 显式指针捕获 | 全捕获阶段无具名用例;显式捕获是拖拽刚需 |
| D6 | 样式 = 自有子集(非 CSS 引擎);MVVM 克制版绑定 | 量级匹配;游戏数据主流代码直写 |

---

## 2. 控件树与对象模型

### 2.1 保留模式与控件基类

控件树是普通 C++ 对象图,不含任何格式概念。JSON/二进制只是加载入口(§7)。

```cpp
class Widget {
public:
    // ---- 身份与树 ----
    Widget* parent() const noexcept;
    UIId    id() const noexcept;                 // interned 名字;测试/调试/序列化/事件引用
    void    setId(UIId Value);

    // ---- 状态(驱动样式伪类与重绘) ----
    EVisibility visibility() const;              // Visible / Hidden / Collapsed(不参与布局)
    bool isEnabled() const;
    bool isHovered() const;                      // 由路由层经 Enter/Leave 维护
    bool isPressed() const;
    bool isFocused() const;                      // 由焦点管理器维护
    float opacity() const;                       // [0,1],子树合成
    RenderTransform const& renderTransform() const;   // 只影响渲染与命中,不影响布局

    // ---- 布局(§3) ----
    virtual Size2D onMeasure(MeasureConstraints C) = 0;   // 约束 → 期望尺寸
    virtual void   onArrange(Rect Final);                 // 定稿并排布子级
    Slot& slot();                                         // 父容器给的布局参数

    // ---- 绘制(§4,产出数据,不触碰 GPU) ----
    virtual void onPaint(IPaintContext& Ctx);

    // ---- 输入(目标阶段,§5.2;EventReply::Handled 停止冒泡) ----
    virtual EventReply onPointerDown(UIPointerEvent const&, Point2D Local);
    virtual EventReply onPointerUp(UIPointerEvent const&, Point2D Local);
    virtual EventReply onPointerClicked(UIPointerEvent const&, Point2D Local);
    virtual EventReply onPointerMoved(UIPointerEvent const&, Point2D Local);
    virtual EventReply onPointerEnter(UIPointerEvent const&, Point2D Local);
    virtual EventReply onPointerLeave(UIPointerEvent const&, Point2D Local);
    virtual EventReply onPointerWheel(UIPointerEvent const&, Point2D Local);
    virtual EventReply onKeyDown(UIKeyEvent const&);
    virtual EventReply onKeyUp(UIKeyEvent const&);

    // ---- 焦点 / 文本 / 无障碍 / 手柄 ----
    virtual void onFocusGained() {}
    virtual void onFocusLost() {}
    virtual ITextInputHandler* asTextInputHandler() noexcept { return nullptr; }
    virtual void describe(UIAccessibilityNode&) const {}   // §12
    virtual infra::ECursorShape cursorShape() const noexcept;

    // ---- 失效(§3.3) ----
    void invalidate(EInvalidationReason R);       // 位标记,沿父链向上传播
};
```

**控件形态**:`LeafWidget`(叶子)、`ContentWidget`(单子)、`PanelWidget`
(多子)。**Slot 家族**:布局参数内联在父容器(不摊平到子控件):
`PanelSlot`(锚点/自动尺寸)→ `LeafSlot`(内边距/对齐)、`FlexibleSlot`
(grow/basis/shrink/alignSelf/margin)、`CanvasSlot`(锚点/偏移/尺寸/对齐/Z 序)。
所有权唯一:容器经 `unique_ptr` 独占子控件;detach 是树结构变更的唯一途径
(§5.9 悬空引用防护依赖此不变式)。[已有:`__ui` 完整实现]

### 2.2 两种构建方式,同一对象模型

```cpp
// 代码式(桌面工具/游戏 HUD 动态部分)
auto& Root  = Window.makeRoot<StackPanel>();
auto& Title = Root.addChild<TextBlock>().setTextKey("main.title");
auto& Btn   = Root.addChild<Button>(UIId{"btnStart"});
Btn.onClicked().connect([&](UIClickEvent const&) { StartGame(); });
```

```jsonc
// 声明式(JSON 作者格式,§7.2;与上等价)
{
  "schema": "pictor.ui/1",
  "root": {
    "type": "StackPanel", "orientation": "vertical", "gap": 12,
    "children": [
      { "type": "TextBlock", "textKey": "main.title", "class": "title" },
      { "type": "Button", "id": "btnStart", "onClicked": "action:main.start",
        "children": [ { "type": "TextBlock", "textKey": "main.start" } ] }
    ]
  }
}
```

### 2.3 反射与类型注册

- **属性反射**:控件属性经 `REFLECT_CLASS/REFLECT_FIELDS` 声明;序列化(§7)、
  样式覆盖(§8.2)、动画目标(§9.1)、检查器(§14.2)共用同一套元数据。
- **类型注册**:`UIWidgetRegistry::registerType<T>()` 登记 `类型名 → 工厂(带
  UIContext)`;JSON 的 `"type"` 经此分派。与 infra::ReflectRegistry 分工:
  前者建树(需上下文),后者做通用属性反射(编辑器)。自定义控件/模组控件
  只加一行注册。[注册表待建;REFLECT 已有]
- **无 RTTI**:类型身份用 `TypeInfo<T>::TypeId` 取址(与 Event 系统同法)。

---

## 3. 布局系统

### 3.1 测量/排布与约束传播

两遍模型:`onMeasure(约束)` 自底向上求期望尺寸 → `onArrange` 定稿。约束携带
min/max(窗口缩放、文字换行都靠它);期望尺寸在"约束 + 子树版本"键下缓存,
命中即跳过(§3.3)。所有尺寸为**逻辑点(DIP)**,物理像素换算在渲染层按窗口
DpiScale 完成。

### 3.2 布局算法族

**(a) 锚点布局** —— 归一化锚点 + 轴心 + 偏移 + 旋转,16 种预设(左上/居中/
拉伸等)。具名用例:血条钉左上、小地图钉右下,任意宽高比不变形。
[已有:`__ui` Layout/WidgetGeometry]

**(b) Flex 子集** —— 本方案的完整语义规格:

| 维度 | 取值 |
|---|---|
| 主轴方向 | Row / RowReverse / Column / ColumnReverse |
| 主轴对齐 | Start / Center / End / SpaceBetween / SpaceAround / SpaceEvenly |
| 交叉轴对齐 | Start / Center / End / Stretch |
| 子项覆盖交叉轴 | AlignSelf(可选,缺省随容器) |
| 间距 | Spacing(主轴方向统一间距) |
| 空间不足策略 | Clip(保持尺寸裁剪,默认)/ Shrink(按 flex-shrink 权重收缩) |
| 子项参数(Slot) | flex-grow(0 默认)/ flex-basis(0=自动)/ flex-shrink(1 默认)/ margin |

换行(wrap)与 flex 网格语义:**[预留]** M5+ 按具名用例评估(工具表单换行)。
[已有:`__ui` FlexibleLayout 覆盖除 wrap 外全部]

**(c) 画布布局** —— 子项按各自锚点/偏移/对齐/尺寸独立放置 + 显式 Z 序
(值大者后绘制、先命中)。[已有:`__ui` CanvasPanel]

**(d) 网格布局** —— **[预留]**:设置界面/键位表需求显性化时引入
(行/列模板 + 跨格),M5+。

### 3.3 失效与增量布局

- **失效位标记**:`EInvalidationReason`(IVisual / Paint / Visibility /
  ChildOrder / HitTest / Clipping),位或组合;`normalizeInvalidation` 补齐隐含
  从属原因(IVisual→Paint;Visibility→Paint+HitTest;…);失效沿父链向上传播,
  帧循环消费后清除。[已有:`__ui` 完整实现]
- **消费侧**(§6.1 frame):只对脏子树 measure/arrange;约束缓存命中跳过;
  静态 UI 稳态**零布局**。
- **DPI 变化** = 全树 IVisual 失效(布局缓存按 scale 版本整体作废)。

### 3.4 虚拟化列表

`ListView` 只实例化视口内条目 + 回收池(条目 Widget 复用以零分配);
数据源接口 `IListSource{Count, BuildItem(i), GetItemSize(i)(可选)}`。
具名用例:背包/日志上万条目不建上万节点。[待建,M3]

### 3.5 DPI、安全区与软键盘

根控件携带窗口 DpiScale;布局缓存键含 scale 版本。移动端:根 content insets
吸收 SafeAreaInsets 与 KeyboardInsets(平台事件驱动,桌面端恒零),聚焦的
编辑器经 setCaretRect 上报候选框位置(§5.7)。

---

## 4. 绘制与渲染适配

### 4.1 逻辑/渲染分界与数据流

**UI 内核产出数据,不产出像素:**

```
控件 onPaint → IPaintContext 收"绘制记录" → z 序归并 → UIDrawList 批次
→ IUIRenderer 提交(渲染器实现:顶点缓冲/纹理/批合并/裁剪)
```

依赖方向:ui → renderer 公共类型,数据流相反(依赖反转)。渲染器不知道
"控件/树",只看到 2D 图元流;UI 不知道 GPU/图集实现。

```cpp
struct UICanvasItem {                // 渲染器看到的最终形态
    RenderTextureHandle Atlas;
    std::span<UIVertex> Vertices;    // 位置(逻辑点)/UV/颜色
    Rect Clip;                       // 可空
    float Opacity{1};
    uint64_t SortKey;                // z 序
};
```

### 4.2 绘制原语全集 [已有:基本全套]

线/矩形/圆角矩形/圆/三角/点/任意路径(填充/描边/虚线)/图片(UV 子区域)/
文本运行(§11);九宫格 `drawNineSlice`(图集 + inset)为 M3 必补。
渐变、阴影:**[预留]** M5+。

### 4.3 裁剪 / 变换 / 透明度栈

`push/popClipRect`(含"忽略父裁剪"档,供 tooltip 越界绘制)、
`push/popTransform`、`push/popOpacity` 三类栈,异常安全(栈平衡 RAII)。
滚动容器天然产出裁剪栈;淡入淡出 = 透明度组。[已有]

### 4.4 增量绘制与提交

- 脏子树重建绘制记录 → 批次 diff → 只提交变化;**静态 UI 稳态零提交**。
- `IUIRenderer::submitDrawList(List, ReuseBuffers)`:保留模式提示"数据与上帧
  一致",渲染器复用 GPU 缓冲跳过上传。[接口已有,RHI 实现待建]
- **命中测试与绘制同源**:z 序表同时服务绘制排序与命中(前→后),单一事实
  来源,不与绘制分叉(§5.2)。Z 序索引缓存,仅 ChildOrder 失效时重建
  (消除每帧分配排序)。

### 4.5 图集与纹理管理

- 纹理协议:RGBA8,整张/子矩形更新(`UISampledTextureUpload`)。[已有]
- 字形图集归文本子系统(§11);UI 图集(九宫格/图标)归 UI 资产管线(§7);
  图集预算上限,碎片整理策略后置。
- 真矢量 GPU 细分(Noesis 路线):**[预留]**,出现无级缩放矢量需求时再评估。

---

## 5. 输入与事件系统

### 5.1 四层事件模型(每层职责唯一)

| 层 | 载体 | 职责 | 消费者 |
|---|---|---|---|
| L0 平台事件 | `PlatformEvent`(GenericApplication 队列,优先级分带) | 原生事件翻译、系统语义 | input 模块 |
| L1 输入翻译 | input 模块:边缘事件→input 总线(帧首 flush);连续量→状态快照 | 语义化、去突发 | UI / gameplay |
| L2 控件路由 | `UIPointerEvent/UIKeyEvent…` 树内派发(**UI 模块职责**) | 命中/焦点/捕获/模态 | 控件 |
| L3 控件回调 | 控件信号(UniqueDelegate) + 跨模块总线事件 | 业务通知 | 游戏/绑定 |

分工铁律:命中测试与树内路由**不进总线**;跨模块才走 EventBus;控件对业务
代码暴露强类型信号,总线留给跨模块解耦。

### 5.2 路由模型与事件词汇

**路由模型(决策 D5):目标→冒泡 + 显式指针捕获。** 全捕获阶段(根→目标广播)
无具名用例;显式捕获(drag 期间 move/up 只送捕获者)是拖拽/滑条刚需。加回
条件:出现"面板要在子控件之前拦截全部输入"的用例。

```cpp
enum class ERoutePhase : uint8_t { Target, Bubble };

struct UIPointerEvent {                 // 值语义、无树指针
    EPointerAction Action;              // Down / Up / Move / Scroll
    infra::EPointerKind Kind;
    uint8_t  Button{0}, Clicks{1};      // Clicks 由平台提供(双击无需计时器)
    float    X{}, Y{};                  // 窗口逻辑坐标,派发全程不变
    float    ScrollX{}, ScrollY{};
    uint64_t PlatformSeq{}, FrameId{};  // 录制回放(§5.8)
    ERoutePhase Phase{ERoutePhase::Target};
};

struct UIKeyEvent {                     // ScanCode=物理键位(快捷键);
    bool Down{true};                    // KeyCode=逻辑键位(文本输入)
    uint32_t ScanCode{}, KeyCode{}; uint16_t Modifiers{}; bool Repeat{};
    uint64_t PlatformSeq{};
};

struct UITextEvent {
    bool Editing{false};                // false=提交 true=组合中
    std::string_view Text;              // 派发期有效,留存即拷贝
    int32_t CursorStart{}, CursorLength{};
};
```

消费信号 = 回调返回 `EventReply{Handled,Unhandled}` —— 不引入 consumed 位,
避免"返回值+标志位"两套消费语义。

**悬空引用防护**:路由层缓存的悬停/按下/捕获/焦点指针在每次事件入口按
`TreeDirty`(任何 ChildOrder 失效传播到根即置位)惰性做"parent 链走回根"
校验,断链者置空 —— 稳态零成本,树结构变更安全。

### 5.3 指针交互状态机

```
PointerDown:  hitTest(模态感知) → Target
              无目标:清焦点(点背景桌面惯例)
              目标可聚焦(Button 1):requestFocus(按下即聚焦,桌面惯例)
              记录 {Capture=Target, Source=Target, Start};悬停钉在 Target
              派发 Down:目标 → 未 Handled 沿 parent 冒泡

PointerUp:    有按下状态才处理
              Up 派发给捕获者(拖出也能复位按压态)
              Source == 当前命中 → 补发 Clicked(按下释放同目标)
              清状态;重建悬停

PointerMoved: 捕获期间:Move 只给捕获者(悬停钉住,无 Enter/Leave 风暴)
              否则:悬停链 diff(先旧链 Leave 深→浅,再新链 Enter 浅→深)
              Move 只派发目标(不冒泡:每帧上千次,冒泡无具名用例)
              光标形状 = 悬停控件 cursorShape()(仅变化时调平台)

PointerWheel: 悬停目标 + 冒泡;未消费冒泡即滚轮链式的天然落点
              (内层 ScrollBox 滚到底,外层继续)
```

- **拖拽判定**:移动超阈值(默认 4 DIP)→ 捕获者收到 DragStarted(§5.6 动作
  或显式事件);`setPointerCapture/releasePointerCapture` 供滑条/拖拽把手显式
  声明捕获。[阈值判定 M3;捕获 API 与 M1 路由同建]
- **触摸合成**:单点 → 合成鼠标语义(TouchBegan/Moved/Ended → Down/Move/Up);
  多点手势 **[预留]** M6+。

### 5.4 键盘与焦点系统

- **焦点链**:树序(preorder)收集 `isFocusable()` 控件;Tab 前进、Shift+Tab
  后退、末端回绕;按需重建(人速操作 O(n) 可接受,链缓存后置)。
- **焦点事件顺序**:requestFocus → 旧 onFocusLost → 新 onFocusGained
  (与按钮状态机兼容:失焦复位按压态)。
- **窗口失焦**:焦点对象保留、标记失效(键盘不派发、焦点框淡绘);得焦恢复。
- **导航键优先级**:Tab/Shift+Tab 由焦点管理器处理,先于控件派发;
  编辑器经 `wantsKeyForText()` 声明吃掉 Tab(§5.7)。
- 方向键网格导航:**[预留]** M6 手柄模式。

### 5.5 模态与路由栈(CommonUI 输入路由栈模式)

每窗口一个路由栈:模态 push → 命中测试与键盘路由**只看栈顶子树**;
背景点击被屏障吞掉(可配 `OnBarrierClick` 关闭回调);Tab 焦点陷阱在栈顶;
push 保存焦点、聚焦模态内首个可聚焦控件,pop 恢复;支持嵌套。

```cpp
enum class EModalDismiss : uint8_t { None, OnBarrierClick };
class ModalStack {
    void push(Widget* Root, EModalDismiss Mode);
    void pop();
    Widget* top() const noexcept;
};
```

### 5.6 动作与命令系统

- `UIAction{Id, ETriggerKind, 默认绑定}`;按键/手柄按钮 → 动作表 → 焦点控件
  `onAction(UIActionContext const&)`;键盘未消费按键落入动作表(§5.4 之后)。
- **上下文动作表**:每个窗口维护动作上下文栈(菜单打开 push 一套绑定)。
  具名用例:手柄"确认/返回"在菜单/背包/对话框三上下文各不同义;桌面端
  Ctrl+C 到 TextEdit 是复制、到其它控件是自定义动作。
- JSON 事件引用 `"onClicked": "action:main.start"` 经动作表解析 —— 模组文件
  不能注入任意代码(§7.6)。[待建,M6]

### 5.7 文本输入与 IME

聚焦带 `ITextInputHandler` 的控件 → `startTextInput(窗口, caretRect)`;
TextEditing → `updateComposition`(组合串预览,含下划线绘制);
TextInput → `commitComposition + insertText`;caret 变化 → `setCaretRect`;
焦点离开 → `stopTextInput`。这是中文/日文桌面应用的及格线。
[接口 M1,TextEdit 实现 M3]

### 5.8 事件时序、确定性与录制回放

```
主循环: pump/drain(平台) → 逐事件同步派发(函数调用语义)
        → tick(dt)(动画/悬停计时) → frame()(失效消费+提交)
```

- 平台事件按队列顺序(优先级带内 FIFO)派发,UI 树内同步调用,调试器可直接断点;
- `PlatformSeq/FrameId` 透传 → 录制 = 记录 drain 序列,回放 = 注入合成事件,
  dispatcher 状态确定(§15.4 验收)。

---

## 6. 窗口与平台接合

### 6.1 门面

```cpp
class UIWindowRoot : public CanvasPanel {          // 每窗口一棵树
public:
    explicit UIWindowRoot(infra::WindowRef W);
    void processPlatformEvent(infra::PlatformEvent const& E);
    void tick(float Dt);
    UIDispatcher& dispatcher(); FocusManager& focus(); ModalStack& modals();
    infra::WindowRef window() const;  float dpiScale() const;
};

class UIApplication {                              // 主线程禁锢
public:
    bool initialize(infra::IGenericApplication& App, IUIRenderer& Renderer);
    void shutdown() noexcept;
    UIWindowRoot* rootFor(infra::WindowRef W);     // 惰性创建;窗口销毁 → 树销毁
    void processPlatformEvent(infra::PlatformEvent const& E);   // 按 E.Window 分派
    void tick(float Dt);
    void frame();                                  // §4.4 失效消费 + 提交
};
```

平台事件翻译见附录 D。平台级复用面:窗口/显示器/DPI 事件、键鼠触摸文本
事件、剪贴板/IME/光标服务、系统字体发现 —— 全部经 infra::GenericApplication,
一行原生代码不碰。

### 6.2 多窗口与混合 DPI

每窗口独立根树、焦点、路由栈、悬停链;窗口关闭 → 整树销毁。
逻辑点布局 + 每窗口 DpiScale;跨屏拖动触发 DpiChanged → 布局缓存整体作废。
多窗口 UI 线程 = 每线程独立 UIApplication 实例(数据禁锢,§15.3)。

### 6.3 桌面集成(M3 验收项)

| 项 | 规格 |
|---|---|
| 剪贴板 | 文本首期(IServices 已有);图片/富文本 **[预留]** |
| 撤销/重做 | TextEdit 完整撤销栈(合并连续输入,步数上限) |
| 拖放 | 应用内:指针捕获 + DropTarget 接口;系统文件拖入:平台 Drop* 事件(§6.5 缺口) |
| 文件对话框 | 系统对话框(平台补 IFileDialogService) |
| 光标 | 悬停控件声明 cursorShape,仅变化时调平台 |
| 窗口装饰 | 原生边框首期;自绘标题栏 **[预留]** M6+(编辑器用) |

### 6.4 移动端

安全区/软键盘 insets 吸收进根 content;软键盘遮挡 → 编辑器滚入可视区;
触摸合成(§5.3)。**[预留]** M6+ 随平台后端点亮。

### 6.5 平台缺口(具名用例已立,随平台后端补)

文件拖放事件(DropFile/DropText/DropBegin/DropEnd)、系统文件对话框 —— SDL3
已有对应能力,扩 PlatformEvent 词汇 + 后端翻译即可;读屏桥见 §12.2。

---

## 7. 序列化与资产管线

### 7.1 格式无关三层(期望 1 的核心)

```
UIWidget 树(纯 C++,§2)
   │  Ui 编解码:toUiAdt/fromUiAdt("type" 标签 + 注册表工厂 + 反射属性)
   ▼
SerdeADT(格式无关中间层;SerdeMetadata.Tag 即类型标签)[已有]
   │  SerdeEngine 后端(插件式)[已有抽象]
   ▼
JSON/TOML(作者格式,可读可改)[已有]    Binary(发布格式)[待建]
```

引擎代码只认识 SerdeADT;换后端不碰业务代码 —— "与具体格式无关"在既有
infra/serde 里已经成立,UI 只需定义树编解码与二进制引擎。

### 7.2 JSON 作者格式规格

- 结构:`{schema, styles, root}`;节点 = `{type, id?, class?, 内联样式覆盖?,
  动作引用?, 绑定?, 布局字段与插槽字段, children}`;
- 每个子节点与**插槽配置并列**(布局参数在 Slot 上):`{slot:{…}, …控件字段}`;
- 引用:样式/字体/图集/本地化表一律 GId(`theme://main`、`loc:main.title`);
- 事件引用:`"onClicked": "action:main.start"`(动作表解析,§5.6);
- 注释:JSONC(允许 `//` 与块注释),作者友好;
- 错误报告:解析/校验错误必须带 `文件:行:列 + 字段路径 + 建议`(现有引擎
  只给消息,UI 层补位置信息)。

### 7.3 二进制编码(SerdeBinaryEngine,决策 D3)

自研反射驱动引擎,不用 FlatBuffers/Cap'n Proto:二进制与 JSON 必须是**同一
协议的两个编码**(FlatBuffers 需独立 schema+codegen,破坏 Reflect 单源事实;
且加载总要实例化控件,零拷贝收益有限)。布局(附录 C):容器(magic+版本+
端序/校验+TOC[schemaVer])+ 字符串表 intern + 变长整数 + 稳定字段 ID。

### 7.4 资产管线

```
.ui.json(作者) ── ui-cook(构建期) ──▶ .ui.bin(发布)
                       │ schema 校验 + 带行列报错
                       ▼
              dev 构建:JSON 直载 + 热重载(文件变更 → 校验 → diff → 重建
              受影响子树,焦点/滚动尽量保持;release 关闭文本解析)
```

运行时永不解析文本(dev 热重载是显式例外)。具名用例:改按钮文案立等可见。

### 7.5 版本演化与迁移(协议的一部分)

每 chunk 独立 `schemaVer` + 加法演化(只加字段、只弃不删、读者跳过未知字段);
migrator(v, v+1) 注册制:读旧版本链式升级,写出永远最新。
具名用例:1.0 存档里的 UI 布局在 1.3 打开。

### 7.6 不可信输入安全(模组)

硬上限:树深 ≤ 64、节点数、字符串长度、文件大小;环检测;索引越界检查;
任何失败 → 占位控件 + 告警,**不崩溃**;必须有模糊测试(§15.4)。

---

## 8. 样式与主题

### 8.1 样式表语言(子集,非 CSS 引擎)

```
stylesheet := (rule | comment)*
rule       := selector '{' declaration* '}'
selector   := (type | '*') ('.' class)* ('#' id)? (':' state)*
            | selector '>' selector        // 直接子级
            | selector ' ' selector        // 后代
declaration:= property ':' value ';'
```

- **属性**:颜色、字体族/字号/字重、内边距/边距、圆角、描边、背景(纯色
  首期,渐变/纹理后置)、可见性过渡时长;
- **单位**:dp(默认逻辑点)、px、em(相对字号);% 仅限几何上下文;
- **伪类**:`:hover :pressed :focused :disabled`(由控件状态位驱动,§2.1);
- **主题变量**:`@accent` 等具名变量,主题(§8.3)统一注入;
- 完整 CSS 否决(量级/公共头三禁),加回条件见 §17。

### 8.2 级联、继承与具体性

- 具体性:(id 数, class 数, type 数);伪类不增加具体性,而是**状态层叠加**
  (基础层规则 → 状态层规则,状态激活时覆盖);
- 继承:字体/颜色/文本属性沿树继承,几何属性不继承;
- 覆盖顺序:主题默认 < 类型规则 < class < id < 控件内联(代码直设);
  同层后者覆盖前者;
- **解析一次、编译成缓存**:热路径零选择器计算;属性变化按 §2.3 反射
  set + 失效传播。

### 8.3 主题

调色板(语义角色)/字体规模/控件皮肤三件套;深/浅主题 = 换样式表根 +
变量表;多窗口共享同一已编译主题(只读共享)。
[已有:`__ui` Palette(7 角色)可作起步;完整主题 M5]

### 8.4 热重载

样式表与控件树共用 §7.4 热重载通道:变更 → 重解析 → 全树样式失效 → 增量重绘。

---

## 9. 动画与过渡

### 9.1 属性动画与关键帧

```cpp
struct UIAnimation {
    UIId   Target;              // 控件 id(相对路径可选)
    PropertyPath Property;      // §2.3 反射属性(transform/alpha 优先)
    float  Duration{0}, Delay{0};
    EEasing Easing{EEasing::Linear};
    std::vector<UIKeyframe> Keys;   // 空 = 从当前值到 To
    std::optional<float> To;
    int    RepeatCount{1}; bool Reverse{false};
};
```

目标属性经反射解析 → 值写入走失效传播,布局/样式/绘制自然增量更新。
**合成友好属性**(transform/alpha/颜色)优先:不进布局热路径,归绘制记录层。

### 9.2 缓动函数目录

linear / quad / cubic / quart / expo / sine / back / bounce / elastic;
各带 in / out / in-out 三形态。[待建,M5]

### 9.3 状态过渡

`:hover` 等伪类切换自动生成过渡(样式声明 `transition: background 120ms`),
复用同一动画引擎 —— 按钮按压反馈零手写。

### 9.4 时间模型与确定性

动画在 `tick(dt)` 推进;可选固定步长(dt 量化)保证录制回放确定性;
widget 销毁 → 动画自动取消(§5.9 同套防护)。

---

## 10. 数据绑定与本地化

### 10.1 三通道数据流(克制版)

1. **代码直写属性**(默认,游戏热路径);
2. **单向绑定**:observable → 控件属性(血条 ↔ 生命值);
3. **双向绑定**:TextEdit ↔ 设置值(设置界面)。
完整 MVVM 否决(游戏数据主流代码直写;Noesis 是 MVVM 但面向 XAML 生态),
加回条件:编辑器/工具链数据驱动需求显性化。

### 10.2 可观察对象与生命周期

```cpp
template<class T> class IUiObservable {
public:
    virtual T get() const = 0;
    virtual SubscriptionHandle subscribe(void (*)(T const&)) = 0;   // 复用 EventBus 句柄语义
};
void bind(Widget& W, PropertyPath P, IUiObservable<Auto> const& Obs);      // 单向
void bindTwoWay(Widget& W, PropertyPath P, IMutableObservable<Auto>& Obs); // 双向+循环防护
```

绑定句柄随控件销毁自动断开;变更 → 反射 set → 失效传播,与样式/动画同一条链。

### 10.3 本地化

- 文本一律 `LocKey`(interned);语言表是资产(`uiloc`),走 §7 管线;
- 语言回退链:zh-Hans → zh → en → 源语言;占位符 `{0}`;复数规则 **[预留]**;
- **溢出策略**:Clip / Ellipsis / Wrap / ScaleToFit,按控件声明(德语长文本
  在固定宽按钮里的截断是标准验收);
- RTL:段落方向检测 + 镜像布局 **[预留]** M5+(§11.6 bidi 边界)。

---

## 11. 文本子系统(UI 工作量的一半)

### 11.1 职责划分

| 职责 | 归属 |
|---|---|
| 系统字体发现/匹配/回退链 | infra::IFontManager(平台层,已有) |
| 字体文件解析、整形、光栅化 | infra::platform::FontTextBackend(FreeType+HarfBuzz 低层封装) |
| 图集页/字形缓存/纹理上传 | caelum FontService(经 IUIRenderer) |
| 排版(换行/截断/对齐/光标簇) | infra FontTextBackend + caelum TextLayout |
| 度量消费、绘制文本运行 | UI 内核(度量与光栅解耦:布局只需 advance) |

### 11.2 能力与边界

已有:1024² 图集页、灰度 + 彩色 emoji、缺字回退链、自动换行(Unicode 空白
边界,超长词允许溢出)、UTF-32 布局与光标簇、按 PixelScale 分页(多 DPI)。
已知边界:bidi 是"每段落单方向"简化实现(完整双向算法 **[预留]** M5+);
度量不含斜体/变音符外伸(记入排版 API 文档)。变量字体 **[预留]**。
入口统一:FontService 保留按路径快路径 + 新增按 FontMatchRequest 入口
(内部优先 IFontManager,失败回退 SystemFonts/内置字体,headless 降级随包)。

### 11.3 排版能力清单

换行策略(词边界/任意字符/CJK 逐字)、截断模式、水平/垂直对齐、行高、
字间距、制表位。TextLayout 输出:行、簇、caret 位置(IME 组合预览与
TextEdit 选区都消费它)。[已有大部分]

---

## 12. 无障碍(桌面可信度门槛)

### 12.1 无障碍树模型

```cpp
struct UIAccessibilityNode {
    EAccessibilityRole Role;       // Button/TextEdit/List/Slider/...
    std::string Name, Value, Description;
    Rect    Bounds;                // 屏幕坐标
    bool    Focusable;
    std::vector<EAccessibilityState> States;   // Checked/Selected/Disabled/...
    std::vector<EAccessibilityAction> Actions; // Invoke/Increment/SetValue/...
    std::vector<UIAccessibilityNode> Children;
};
// Widget 侧:virtual void describe(UIAccessibilityNode&) const;
```

树由根按需导出(describe 遍历);焦点/选区变化经事件推送桥接层。
接口与空后端进 M1;首个平台桥(Windows UIA)M5+。

### 12.2 平台桥接(分阶段)

Windows UIA / macOS NSAccessibility 原生桥;Linux 评估 AccessKit
(跨平台库,行业通行做法)。桥接是可选依赖(服务注册表,机制 B)。

### 12.3 缩放与对比度

UI 缩放 = 根级 Scale(独立于 DPI,渲染层完成,不进布局);高对比度主题 =
预置主题包(§8.3)。

---

## 13. 游戏特性

### 13.1 手柄导航与虚拟光标

- **导航模式**(首选,CommonUI 风格):焦点链 + 方向键移动焦点(树序 + 控件
  声明的方向提示 **[预留]**),焦点矩形绘制(`paintsFocusRing()`,§2.1);
- **虚拟光标模式**:**[预留]**,手柄摇杆驱动合成指针事件(复用 §5.3 全链路);
- 模式按设备热切换(DeviceConnected 事件驱动)。

### 13.2 动作映射与上下文

§5.6 动作系统即手柄/键盘统一出口;上下文栈 = 输入路由栈的孪生结构
(同一窗口内联动)。

### 13.3 世界空间 UI 与渲染到纹理(预留)

UIWindowRoot 渲染到离屏纹理(渲染器支持 render target 后)→ 3D quad 贴图;
交互经虚拟指针注入(§13.1 同一机制)。M6+。

### 13.4 HUD 与性能预算

HUD = 锚点布局(§3.2a) + 绑定(§10) + 增量绘制(§4.4):稳态零分配零提交;
帧预算:UI 全部(路由+布局+绘制)在固定帧点完成,超预算由 tracer 暴露。

---

## 14. 工具链与调试

### 14.1 UI 编辑器(M6,自举验收)

用 Pictor UI 自写编辑器:树视图 + 属性检查器(反射驱动,§2.3)+ 样式编辑器
+ 实时预览(热重载 §7.4)+ 保存 .ui.json —— 同时是桌面能力的总验收。

### 14.2 运行时检查器与调试

悬停高亮/命中测试可视化(dispatcher 观测接口,§5.2)、绘制列表检查、
事件日志(seq 排序)、失效传播可视化。

### 14.3 录制回放与自动化

录制 = PlatformEvent 流落盘(§5.8);回放注入 → 状态确定性;配合黄金测试
(§15.4)做回归。远程调试(socket)协议 **[预留]**。

---

## 15. 性能与工程纪律

### 15.1 性能合同(软目标;零分配是硬指标)

| 路径 | 合同 |
|---|---|
| 静态 HUD 稳态 | 零分配、零提交、零布局 |
| 指针移动 | 命中缓存 + Z 序缓存:不遍历全树、零分配 |
| 局部脏更新 | 只重测受影响子树 + 增量 paint |
| 事件派发 | 目标+冒泡 = 纯指针追逐,单事件 ≤ 微秒级 |
| 焦点遍历(Tab) | O(n) 冷路径(人速),零分配 |
| 1000 节点表单 | 布局+绘制 < 1ms(基准仲裁) |
| 万条列表 | 虚拟化,仅视口节点存活 |
| 文件加载 | 二进制直载无文本解析;失败降级不崩溃 |

### 15.2 内存策略

列表条目回收池、字符串 intern(字符串表/样式/本地化键)、图集预算上限、
已编译样式与主题只读共享、动画/绑定句柄随控件 RAII。

### 15.3 线程模型(数据禁锢)

UI 整体禁锢主线程(Debug 断言、Release 契约);多窗口线程 = 每线程独立
UIApplication 实例,跨线程唯一通道是平台事件队列/EventBus inbox;
UI 内部结构永不跨线程。

### 15.4 测试策略

单元(布局/路由/焦点/序列化往返)· 黄金测试(paint 指令快照逐字节对比)·
模糊测试(不可信 .ui.bin/.ui.json,§7.6)· 基准(tracer/Bm)· 平台等价测试
(同一输入脚本,Null/Mock 后端归一化事件流一致)。
M1 路由层验收清单:嵌套命中/Z 穿透/点击语义/捕获语义/冒泡(父 LocalPoint
正确)/悬停链顺序/焦点链循环/模态陷阱/文本路由/悬空引用(按下后 detach 无
崩溃)/10 万次移动零分配/同序列回放状态一致/窗口失焦焦点保留 —— 13 条。

### 15.5 反模式清单

❌ UI 内核 include 渲染器/平台实现头 · ❌ 热路径字符串比较/分配/
std::function/mutex · ❌ 每帧整树 measure/paint · ❌ 命中与绘制两套 z 序 ·
❌ 回调留存事件引用越界(值语义) · ❌ 树内路由走总线 · ❌ 运行时解析文本 ·
❌ 万能 CSS 引擎 · ❌ 用事件替代模块内函数调用 · ❌ 全局单例总线包打天下。

---

## 16. 标准控件目录

| 控件 | 核心属性 | 事件/信号 | 无障碍角色 | 阶段 |
|---|---|---|---|---|
| TextBlock | text/locKey、font、size、color、对齐、wrap、截断模式 | — | StaticText | M2 |
| Button | 内容、背景/悬停/按下/禁用色、圆角、描边、内边距 | Clicked/Down/Up/Hover/Pressed;Space/Enter 键盘触发 | Button | M2 |
| TextEdit | 单/多行、占位符、选区、撤销栈、IME、过滤 | TextChanged/Committed | TextEdit | M3 |
| Slider | 范围/步进/方向、拖动捕获 | ValueChanged | Slider | M3 |
| CheckBox | 三态 | Toggled | CheckBox | M3 |
| ProgressBar | 0..1 或离散;绑定驱动 | — | ProgressBar | M3 |
| ImageWidget | 图集 UV/填充模式(拉伸/平铺/居中)/九宫格 | — | Image | M2/M3 |
| ScrollBox | 滚动范围、滚轮链式、滚动条(可选) | Scrolled | ScrollBox | M3 |
| ListView | 虚拟化、数据源、选中/多选 | SelectionChanged | List | M3 |
| Dialog | 模态根、标题/内容/按钮组、屏障行为 | 关闭回调(§5.5) | Dialog | M3 |
| MenuBar / ContextMenu | 条目树、快捷键显示、子菜单弹出 | ItemSelected | Menu | M3 |
| Tooltip | 悬停延迟/跟随/越界绘制(忽略父裁剪) | — | Tooltip | M3 |
| TabBar / 选项卡 | 页头 + 内容栈 | PageChanged | TabList | M5 |
| TreeView | 虚拟化 + 展开/折叠 | ItemExpanded | Tree | M5 |
| 自定义控件 | §2.3 注册制 | — | describe() | 任意 |

[已有:`__ui` 已含 Button/Text/Image/CanvasPanel/FlexibleBox/HBox/VBox]

---

## 17. 关键决策与权衡(含否决项与加回条件)

| 决策 | 内容 | 否决的替代 | 加回条件 |
|---|---|---|---|
| D1 保留模式 | 稳定对象模型是序列化/样式/绑定/无障碍/热重载共同前提 | 即时模式作主 UI | 临时调试 UI 以独立调试层引入 |
| D2 Flex 子集 | 语义子集+编译缓存;锚点+画布+网格(预留) | 完整 CSS 引擎 | 必须复用 Web 组件的具名用例 |
| D3 自研二进制 | 与 JSON 同一协议;复用 Reflect | FlatBuffers/Cap'n Proto | 实测需要 mmap 零拷贝 |
| D4 FT+HB | 行业标准、许可友好 | stb(应急)/自研 | — |
| D5 路由 | 目标→冒泡+显式捕获;Move 不冒泡;Up 先给捕获者 | 全三阶段捕获 | 面板需在子级前拦截全部输入 |
| D6 样式子集+克制绑定 | 自有样式语言;三通道绑定 | 完整 CSS;完整 MVVM | 工具链数据驱动需求显性化 |
| D7 消费语义 | 返回 EventReply,不引入 consumed 位 | 返回值+标志位并存 | — |
| D8 增量绘制 | 脏子树重画 + GPU 缓冲复用,稳态零提交 | 每帧全量重建 | — |
| D9 运行时零文本 | release 只读 .bin | 运行时解析 JSON | 模组生态强制(白名单+上限) |
| D10 文本自有图集 | 图集页 + 九宫格;矢量后置 | 真矢量 GPU 渲染 | 无级缩放矢量需求 |

---

## 18. 实施路线图(功能里程碑,每步可独立验收)

| 里程碑 | 内容 | 验收标准 |
|---|---|---|
| **M1 内核与路由** | 控件树/布局/失效/绘制列表(既有内核收编)+ 窗口门面 + 路由层(dispatcher/焦点/模态/悬停链)+ 无障碍接口与空后端 | headless:Null 渲染器记录 DrawList,合成 PlatformEvent 跑通 §15.4 的 13 条路由单测 + 零分配断言 |
| **M2 渲染对接** | RHI 上实现 IUIRenderer(顶点池/纹理局部上传/ReuseBuffers)+ 系统字体发现统一入口 + 首窗口上屏 Text/Button | 首像素;中英文渲染含回退;静态 UI 稳态零提交;多窗口 |
| **M3 桌面控件集与桌面集成** | §16 的 M3 行全部控件 + IME/剪贴板/撤销 + 多窗口混合 DPI + 应用内拖放 | "设置对话框"样例全功能;万条列表虚拟化基准 |
| **M4 序列化管线** | §2.3 反射接入 + 树编解码 + SerdeBinaryEngine + ui-cook(带行列报错)+ 迁移器 + dev 热重载 | JSON→bin→加载等价;坏文件降级;旧版本链式迁移;热重载保住焦点 |
| **M5 样式/动画/绑定/本地化/无障碍** | 样式表子集+主题+热重载;动画/状态过渡;三通道绑定;LocKey+RTL 预留;首个无障碍桥 | 深浅主题热切;血条绑定;中/英/德三语;读屏可遍历 |
| **M6 游戏特性与工具链** | 手柄导航+动作系统(上下文栈);UI 编辑器/检查器/录制回放 | 手柄全流程操作菜单;编辑器建树存 .ui.json;回放一致 |

风险注记:M1 是设计风险点(路由语义与生命周期),接口按 §5 冻结后不返工;
M2 的 RHI 适配是工程量最大的单步;M4 的报错体验决定作者格式是否被人接受。

---

## 附录 A:JSON 作者文件完整示例

```jsonc
// MainMenu.ui.json —— 人类可读可改的作者格式
{
  "schema": "pictor.ui/1",
  "styles": "theme://main",                       // 主题样式表(GId)
  "root": {
    "type": "Canvas",
    "children": [
      {
        "type": "StackPanel", "id": "centerColumn",
        "slot": { "anchors": [0.5, 0.5], "pivot": [0.5, 0.5] },   // 锚点(插槽字段并列)
        "orientation": "vertical", "gap": 12,
        "children": [
          { "type": "TextBlock", "class": "title", "textKey": "loc:main.title" },
          { "type": "Button", "id": "btnStart", "class": "primary",
            "onClicked": "action:main.start",     // 动作引用(§5.6)
            "children": [ { "type": "TextBlock", "textKey": "loc:main.start" } ] },
          { "type": "Button", "id": "btnQuit", "onClicked": "action:main.quit",
            "children": [ { "type": "TextBlock", "textKey": "loc:main.quit" } ] }
        ]
      },
      { "type": "ProgressBar", "id": "health",
        "slot": { "anchors": [0, 1], "position": [24, -24] },
        "bind": { "value": "player.health" } }    // 单向绑定(§10)
    ]
  }
}
```

## 附录 B:关键接口草图(其余见正文)

```cpp
// IPaintContext —— onPaint 的产物收集器[已有实现]
class IPaintContext {
public:
    virtual void drawLine(Point2D A, Point2D B, Color T, float W=1) = 0;
    virtual void fillRect(Rect R, Color T) = 0;
    virtual void fillRoundedRect(Rect R, float Radius, Color T) = 0;
    virtual void fillPath(std::span<Point2D const>, Color T) = 0;
    virtual void drawNineSlice(Rect R, NineSliceRef N) = 0;        // M3
    virtual void drawImage(TextureHandle, Rect Dst, Rect UV, Color Tint) = 0;
    virtual void drawTextRun(std::span<ShapedGlyph const>, AtlasRef) = 0;
    virtual void pushClip(Rect R) = 0;  virtual void popClip() = 0;
    virtual void pushTransform(UITransform const&) = 0; virtual void popTransform() = 0;
    virtual void pushOpacity(float O) = 0; virtual void popOpacity() = 0;
};

// 样式查询(§8.2,编译后缓存)
class StyleSheet {
public:
    static std::expected<StyleSheet, StyleError> parse(std::string_view Source);
    ResolvedStyle query(std::string_view TypeName, std::span<InternedString const> Classes,
                        UIId Id, EWidgetState States) const;
};

// 无障碍后端(§12.2,可选依赖)
class IUiAccessibilityBackend {
public:
    virtual ~IUiAccessibilityBackend() = default;
    virtual void publishTree(UIAccessibilityNode const& Root) = 0;
    virtual void notifyFocus(UIAccessibilityNode const&) = 0;
};
```

## 附录 C:二进制容器布局

```
+0x00  magic     4B   "PTUI"
+0x04  version   u16  主.次
+0x06  flags     u16  bit0 大端? bit1 校验算法
+0x08  checksum  u32
+0x0C  tocCount  u32
+0x10  TOC[]           { typeId u32 | offset u64 | size u32 | schemaVer u16 }
+0x??  chunk…          每 chunk:
         stringTable: count u32 + [ len varint + utf8 ]
         records:     [ typeIdx varint | idIdx varint(可选) |
                        fieldTag varint + value(varint/字符串索引/GId)… |
                        childCount varint + childIndex[] ]
```

要点:字符串 intern、变长整数、稳定字段 ID(加法演化依赖)、TOC 按 typeId
索引(各模块只读自己认识的 chunk)。

## 附录 D:平台事件 → UI 翻译表

| PlatformEvent::Type | 层 | 动作 |
|---|---|---|
| PointerDown | UIDispatcher | §5.3 Down:命中(模态感知)→ 聚焦 → 按下状态 → 目标+冒泡 |
| PointerUp | UIDispatcher | §5.3 Up:捕获者优先 → 同目标补 Click → 清状态 → 重建悬停 |
| PointerMoved | UIDispatcher | §5.3 Move:捕获优先 / 悬停链 diff + 目标派发 + 光标形状 |
| PointerScroll | UIDispatcher | 悬停目标 + 冒泡(滚轮链式落点) |
| KeyDown/KeyUp | UIDispatcher | Tab 导航 → 焦点目标+冒泡 → 动作表(§5.6) |
| TextInput/TextEditing | UIDispatcher | 冒泡找 ITextInputHandler(§5.7) |
| WindowResized/PixelSizeChanged | UIApplication | 根 bounds + 全失效 |
| WindowDpiChanged | UIApplication | scale 版本 + 布局缓存整体作废 |
| WindowFocusGained/Lost | UIApplication | 焦点保留/恢复 + 清悬停链 |
| WindowDestroyed/CloseRequested | UIApplication | 根销毁 / 模态确认钩子 |
| SafeArea/KeyboardInsets | UIApplication | 根 content insets + 失效 |
| Touch*(移动端) | UIDispatcher | 单点合成指针事件(§5.3) |

## 附录 E:参考实践

- [Slate/UMG 与 CommonUI 生态(2026)](https://github.com/intendednull/buiy/blob/main/docs/prior-art/unreal-slate-umg/ecosystem-and-comparisons.md)
- [游戏引擎 UI 系统全景:NoesisGUI/RmlUi/Coherent/UI Toolkit(2026)](https://raw.githubusercontent.com/intendednull/buiy/refs/heads/main/docs/prior-art/README.md)
- [作者格式 ↔ 运行格式分离与资产编译器实践](https://github.com/UnitBuilds-CC/Merkles-World/blob/main/docs/09-asset-pipeline.md)
- 仓库内:`infra/serde`、`infra/platform`、`infra/event`、`__ui/`
