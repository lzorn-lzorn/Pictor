# Caelum 代码评审与差距评估(渲染除外)

> 评审对象:`src/caelum/` 全部 21 个对外头 + 13 个实现文件 + 测试(约 7.4k 行)。
> 方法:通读全部代码;`-Wall -Wextra` 构建;**ASan+UBSan** 跑 50 个现有测试;
> 3 个定向复现程序验证可疑路径(复现代码见附录 A)。
> 结论对照基准:[UI系统设计方案.md](UI系统设计方案.md) 与业界实践
> (Slate/UMG、UI Toolkit、WPF)。

---

## 0. 结论摘要

**内核质量高、表现层为空。** 控件树/布局/失效/绘制记录/路由这套"最难的部分"
完成度约 78%,且大量细节超出参考实现(三态可见性、测量缓存、Z 序索引缓存、
悬空防护、零分配悬停 diff、稳态零重建);但**文本、样式、动画、绑定、序列化、
控件集(3/15)几乎全部未动**,按 [设计文档](UI系统设计方案.md) 的路线图,
还有 M3–M5 的工作量。同时存在 **1 个可崩溃的内存安全缺陷 + 2 个严重设计/契约
缺陷**,必须在接入引擎前修复。

## 1. 严重问题(必须先修)

### P0-1 控件在自身事件回调中被销毁 → heap-use-after-free(ASan 证实)

**路径**:按钮 OnClick 回调里 `TakeChild` 销毁按钮(即"点关闭按钮关对话框",
最常见的 UI 模式)→ `ProcessPointerEvent(Up)` 中局部指针 `Current` 悬垂 →
`UpdateHover` 解引用 → 崩溃。

```
ERROR: AddressSanitizer: heap-use-after-free
#0 caelum::ui::Widget::GetParent
#1 caelum::ui::Dispatcher::UpdateHover
#2 caelum::ui::Dispatcher::ProcessPointerEvent
#3 caelum::ui::UIRoot::ProcessPointerEvent
freed by: Button::~Button ← PanelWidget::TakeChild ← OnClick 回调
```

**根因**:悬空防护协议(§5.2/§9.9)只清了 dispatcher **缓存**的状态指针,但
事件派发栈上的**局部指针**不受保护;`Button::FireClick` 在已销毁对象上返回
本身也是 UB。
**修复方向**:引入**延迟销毁队列**(Qt deleteLater / Slate deferred removal):
`TakeChild/detach` 在派发深度 > 0 时只摘树不析构,被摘控件移入
`UIRoot::PendingDestroy`,帧末(或事件处理完毕)统一析构。附带把派发栈上的
局部指针问题一并消解(对象活到事件结束)。

### P1-2 ModalStack::NotifyBarrierClick 回调内 Pop → 在已销毁对象上继续执行

`Entry const& Top_ = Stack_.back(); Top_.BarrierClick();` —— 回调里 `Pop()`
销毁该 Entry(含正在广播的 Delegate),`Delegate::Broadcast` 在已销毁对象上
继续执行(违反 basic.life)。本次 ASan 未捕获(内存未复用),但属真实 UB,
同样模式在内存复用时必崩。
**修复方向**:调用前把回调 move 到局部再广播;或先 pop 后通知。

### P1-3 Tab 导航先于 WantsKeyForText —— 违反设计规格(复现证实)

设计 §5.4/§9.5.6:焦点控件 `WantsKeyForText(Tab)==true` 时 Tab 交给编辑器,
否则才做焦点导航。实现里 `ProcessKeyEvent` **无条件先走 `Focus_.Advance`**,
后面的 `WantsKeyForText` 检查永远拿不到 Tab。复现 3:`handler received Tab = NO`。
后果:TextEdit 落成后无法用 Tab 输入,且现在任何想消费 Tab 的控件都被导航
抢走。**修复**:Tab 分支前先查询焦点链上最近一个 ITextInputHandler 的
`WantsKeyForText`。

## 2. 中等问题(P2)

| # | 问题 | 位置 | 影响 |
|---|---|---|---|
| 4 | **命中缓存对非零原点控件永久失效**:缓存命中判定 `HitCache_->ContainsPoint(Local)` 用**局部坐标**比较**父空间** `Bounds_.X/Y`(Widget.cpp:390 的 ContainsPoint 语义与 Dispatcher.cpp:319 的调用不匹配);命中缓存因此几乎从不命中,每次移动都全树遍历 | Dispatcher.cpp:316–325 | §15.1"命中缓存,不遍历全树"合同未达成(零分配合同仍成立,Z 序缓存兜底)。`HitCachePos_` 成员写了不用即此缺陷的痕迹 |
| 5 | **DrawList 裁剪坐标空间未定义**:顶点在 append 时烘焙进**根空间**,而 Widget::Paint 推入的裁剪矩形是**局部空间** `{0,0,W,H}`;批次不携带变换。渲染器拿到的是"根空间顶点 + 局部空间裁剪",无法正确应用 | PaintContext.cpp:106, Widget.cpp:338 | 渲染器实现前必须定契约(推荐:批次裁剪统一记录根空间,append 时把 clip 也经 CurrentTransform 变换) |
| 6 | **RTTI**:`dynamic_cast` 共 10 处(Widget.cpp:196/213/223/232/752/759/767, Dispatcher.cpp:74/84, Slot.cpp:87) | 多处 | 与"无 RTTI"纪律冲突;`Slot` 基类构造器里那处实际恒为 null(基类构造期 dynamic 类型是基类),靠"回存 pending anchor"的旁路才正确 —— 属死代码+误导 |
| 7 | **FindById 不能穿透 >1 层嵌套 ContentWidget**:只递归 Panel 与一层 Content 的子(Widget.cpp:735–778),`Content→Content→控件` 链上查找失败 | Widget.cpp | 热重载/序列化寻址的前置,当前实现有洞 |
| 8 | **Delegate 广播期 Subscribe → 容器扩容 → 迭代器失效 UB**:"broadcast 可重入"仅对退订成立(死槽),订阅(append)会使 range-for 引用失效 | Delegate.hpp:150 | 回调里给同一 Delegate 加订阅即 UB;应推迟 append 或禁重入订阅(断言) |
| 9 | **全树重绘、无脏子树裁剪**:任何 Paint 族失效 → 整树重走 Paint(失效位只用来做根级开关) | Root.cpp:58–75 | 大表单 + 高频悬停时每帧 O(n) 重建绘制列表;§4.4"只重画脏子树"未落地(缓冲复用与稳态零重建已达成) |
| 10 | **paint 路径逐图元分配**:圆角/圆/路径每次调用构造 vector | PaintContext.cpp:39/182/227/278 | 每次重绘分配,违 §15.1 精神(建议 scratch 缓冲复用) |

## 3. 轻微问题(P3)

- `UIRoot` 不持有 `IUIRenderer` → 控件绘制期 `GetRenderer()` 恒空,无法在 paint 中上传纹理(纹理只能引擎侧先行创建);
- 悬停 Enter/Leave 合成事件未透传 `Sequence/FrameId`,录制回放会漏掉悬停事件;
- `Widget::SetPivot` 无失效(直接改成员),经 CanvasSlot 路径才有 IVisual 覆盖;直接调用会画陈旧帧;
- 状态位与回调顺序:焦点 `OnFocusGained` 先于 Focused 位置位、Enter 回调先于 Hovered 位 —— 回调内查询状态拿不到"新值";
- `Button` 拖出再拖回不恢复按压视觉(Leave 复位按压、Enter 不复位);
- CanvasPanel debug"虚线边框"实为实线(与实线分支同实现);
- `ModalStack::Push` 不接受裸 lambda,必须先构造 Delegate(工效);
- `Delegate` 移动构造假设 moved-from vector 为空(标准未保证);`Subscription` 持有 owner 裸指针,owner 先死即悬垂;
- `FlexibleBox` 每次 measure/arrange 分配插槽指针向量(测量有缓存兜底,arrange 每次脏都分配);
- `SetRotation` 无有限性校验(`SetOpacity` 有,不一致);`ContainsPoint` 不支持旋转(有 `IsIdentity` 快剔除挡着,正确);
- 悬停链超过 `kMaxUIDepth`(64)静默截断,无告警;
- 线程禁锢仅 Delegate 注释声明,Widget/Dispatcher 无 Debug 断言(§15.3 设计有);

## 4. 工程卫生

| 项 | 结果 |
|---|---|
| 编译告警 | `-Wall -Wextra` 零告警 |
| 现有测试 | 50/50 通过(覆盖设计 §15.4 十三条 + 拖拽阈值 + 绘制/几何/树/失效) |
| ASan+UBSan | 现有 50 测试全绿;定向复现抓到 P0-1 |
| 公共头三禁 | 遵守(无第三方类型/无实现字段/不含 impl) |
| 文档 | README/CMake 契约清晰,代码注释与设计文档章节互文,质量高 |
| 缺口 | 无纳秒级基准(设计 §15.4 要求);无 clang-tidy/CI;异常依赖未声明(引擎若 -fno-exceptions 构建则无法链接 caelum) |

## 5. 与设计文档的完成度映射(排除渲染)

| 设计章节 | 现状 | 完成度 |
|---|---|---|
| §2 对象模型 | 三态/状态位/测量缓存/Z 序缓存/UIId/悬空钩子全有;**缺反射接入与控件注册表** | 90% |
| §3 布局 | 锚点 16 预设+Flex 全集+画布 Z 序;grid/wrap 按设计预留;**缺虚拟化列表** | 85% |
| §4 绘制 | 基础图元全集;缺九宫格/虚线/文本运行;P2-5 裁剪契约缺陷;增量只有根级 | 65% |
| §5 事件 | 路由状态机完整(目标→冒泡+捕获+焦点+模态+悬停+拖拽+回放 seq);**P0/P1 三处缺陷**;动作系统缺;IME 仅接口 | 70% |
| §6 窗口门面 | UIRoot 单窗口完整;多窗口 UIApplication 门面缺;平台翻译层属引擎侧未做 | 55% |
| §7 序列化 | 仅 StringId/InternTable 基础;**树编解码/二进制引擎/cook/迁移/热重载/安全上限全缺** | 5% |
| §8 样式 | Style 失效位已预留,无任何样式表/主题(Palette 也未收编) | 5% |
| §9 动画 | Tick 空壳 | 5% |
| §10 绑定 | Delegate 信号基础,无 observable/绑定 | 10% |
| §11 文本 | 0(独立 text 模块待建;无 TextBlock/TextEdit) | 0% |
| §12 无障碍 | 节点模型+后端接口有;无导出遍历,Widget::Describe 空 | 15% |
| §13 游戏特性 | 焦点矩形钩子有;手柄导航/动作系统缺 | 10% |
| §14 工具链 | 观测接口+FindById;检查器/编辑器/录制器缺 | 10% |
| §16 控件目录 | Button/CanvasPanel/FlexibleBox(+H/VBox)= **3/15**;TextEdit/ScrollBox/ListView/Dialog/Menu/Tooltip/Slider/CheckBox/ProgressBar/Image/TabBar/TreeView 全缺 | 20% |

**加权估算:核心层(§2–§5)≈ 78%;全系统 ≈ 25–30%。**

## 6. 距"现代 UI 框架"的差距清单(渲染除外)

| 现代框架必备能力 | caelum 现状 |
|---|---|
| 保留模式树/布局/失效/增量 | ✅(含超出参考实现的缓存与三态) |
| 输入路由/焦点/模态/拖拽 | ✅ 机制完整,❌ 有 P0/P1 缺陷 |
| **文本(测量/整形/IME/剪贴板/撤销)** | ❌ 完全没有 —— 最大单块缺口 |
| **样式/主题/伪类/热重载** | ❌ 完全没有 |
| **动画/过渡** | ❌ 完全没有 |
| **数据绑定** | ❌ 完全没有 |
| **序列化与资产管线(JSON↔bin/cook/迁移/热重载)** | ❌ 完全没有 |
| 控件集(文本编辑/滚动/列表/菜单/对话框…) | ❌ 12 个标准控件缺失 |
| 无障碍 | ⚠️ 仅接口 |
| 本地化 | ❌ 没有 |
| 手柄/动作系统 | ❌ 没有 |
| 编辑器/调试器/录制回放 | ❌ 没有 |

一句话回答:**内核(最难的三分之一)已经完成且质量上乘,但"能用"层面的
文本、样式、序列化、控件集几乎为零 —— 距一个可交付的桌面 UI 系统,还差
设计路线图 M3(桌面控件集+文本)–M5(样式/动画/绑定/本地化)的全部工作量,
加上 3 个必须立即修复的正确性缺陷。**

## 7. 建议的推进顺序

1. **修复 P0/P1(约 1–2 天)**:延迟销毁队列、屏障回调 move 语义、Tab 顺序;
   三复现转正为回归测试(含 ASan CI 步);
2. **文本子系统 + TextBlock**(最大单块,解锁桌面可用性):`text` 模块接入
   FreeType/HarfBuzz,UI 侧先做只读 TextBlock;
3. **ScrollBox + ListView**(滚动链式+虚拟化,依赖 P0 修复后的捕获语义);
4. **样式表 §8**(Button 状态色迁移到样式引擎,验证 §2.3 反射接入);
5. **序列化 §7**(依赖反射,与 4 共享元数据单源事实);
6. 动画/绑定/无障碍导出,补齐控件目录,最后 M6 动作系统与编辑器。

## 附录 A:定向复现(简化,完整代码在评审工作目录)

```cpp
// 复现 1:点击回调销毁自身(关闭对话框模式) → ASan: heap-use-after-free
Button* BtnPtr = Btn.get();
BtnPtr->OnClick().Subscribe([&]() { PanelRef.TakeChild(0); });
Root.ProcessPointerEvent(Down(140, 70));
Root.ProcessPointerEvent(Up(140, 70));        // 崩溃: UpdateHover(Current) 悬垂

// 复现 2:屏障回调内 Pop(潜在 UB,本次 ASan 未捕获,违反 basic.life)
Delegate<void()> Barrier; Barrier.Subscribe([&]() { Root.GetModals().Pop(); });
Root.GetModals().Push(ModalPtr, EModalDismiss::OnBarrierClick, std::move(Barrier));
Root.ProcessPointerEvent(Down(500, 500));     // 回调销毁自身 Entry

// 复现 3:Tab 应被文本处理器吃掉 → 实际被焦点导航抢走
EatTabInput Edit; Root.GetFocus().RequestFocus(&Edit);
Root.ProcessKeyEvent(Tab());                  // 结果: handler received Tab = NO
```

## 附录 B:命中缓存失效的论证(P2-4)

`LocalizePoint` 沿祖先链含自身地求逆 → 返回点在控件的**局部空间**,自身矩形
为 `[0,W)×[0,H)`;而 `ContainsPoint` 按**父空间** `[Bounds_.X, Bounds_.X+W)`
判定(Widget.cpp:390)。缓存命中判定用前者比后者 → 任何 `Bounds_.X/Y ≠ 0`
的控件(真实布局中几乎全部)恒不命中 → 每次移动退化为全树命中测试。
正确性不受影响(全树遍历兜底),失效的是 §15.1 的性能合同。

---

## 附录 C:修复记录(全部已落地,2026-12-19)

| 评审项 | 修复 | 回归测试 | 验证 |
|---|---|---|---|
| P0-1 回调中销毁自身 → UAF | 延迟销毁队列:DetachedWidget/WidgetDeleter + Slot 析构/TakeChild 双通道 + 派发深度守卫 + 挂接时子树下发队列 + Up 派发后重新命中 | P0ClickDestroysSelfIsDeferred | ASan 复现 0 错误;聚焦指针即时清空 |
| P1-2 屏障回调 Pop → UB | 回调调用前 move 出栈 | P1BarrierCallbackPopsModal | ASan ✓ |
| P1-3 Tab 先于 WantsKeyForText | 导航前先查询焦点链文本处理器 | P1TabGoesToTextHandlerFirst / P1TabNavigatesWhenHandlerDeclines | ✓ |
| P2-4 命中缓存失效 | 缓存判定改局部坐标(ContainsLocalPoint) | P2HitCacheHitsForOffsetWidgets | 基准:5068ns → 4.5ns |
| P2-5 裁剪契约未定义 | 批次裁剪统一根空间 AABB,推送时烘焙并相交;IgnoreParentClip = 只取自身矩形 | ClipIntersectsAndBakesToRootSpace(更新 ClipStackAndIgnoreParent) | ✓ |
| P2-6 10 处 dynamic_cast | AsPanelSlot + GetChildAt 通用遍历 | 全量回归 | grep 零残留 |
| P2-7 FindById 嵌套缺陷 | 移到 Widget,通用子遍历 | P2FindByIdNestedContent | ✓ |
| P2-8 Delegate 重入/移动/悬垂 | 广播期订阅进待发队列;move 显式清源;Subscription 持存活标志弱引用 | P2DelegateReentrantSubscribeSafe / P2SubscriptionOutlivesOwner | ✓ |
| P2-9 无局部重绘 | 分段缓存(包装空间顶点/裁剪 + 按当前状态重发射) | P2PartialRepaintSkipsCleanSibling / P2PartialRepaintReemitsWithAncestorTransform | ✓ |
| P2-10 绘制逐图元分配 | PaintContext scratch 缓冲复用 | (基准 PartialRepaint) | ✓ |
| P3 Root 无渲染器 | SetRenderer/GetRenderer,Frame 传入 PaintContext | — | ✓ |
| P3 悬停事件无透传 | Enter/Leave 合成事件携带 Sequence/FrameId | P3HoverEventCarriesSequence | ✓ |
| P3 SetPivot 无失效 | 变更即失效 Paint+HitTest | P3SetPivotInvalidates | ✓ |
| P3 状态位回调顺序 | 焦点/悬停位先于回调更新 | P3FocusStateVisibleInCallback | ✓ |
| P3 虚线边框实为实线 | 四边分段实描虚线 | — | ✓ |
| P3 Push 不接受 lambda | 模板重载 | — | ✓ |
| P3 Flex 布局分配 | 成员缓冲复用 | — | ✓ |
| P3 SetRotation 无校验 | 有限性校验 | — | ✓ |
| P3 悬停链静默截断 | Debug 断言 | — | ✓ |
| P3 线程禁锢无断言 | Dispatcher 入口 Debug 断言 | — | ✓ |
| 缺基准 | CaelumBench(5 场景 ns/op) | — | 已跑通 |

维持现状(说明):按钮在捕获拖拽期间保持按压视觉、Up 复位(与主流桌面行为
一致,不修);无 clang-tidy/CI 属工程设施,建议后续引入。

**验证结果**:`-Wall -Wextra` 零告警;64/64 测试通过;**ASan+UBSan 全绿**;
三复现转正;基准:CachedHit 4.5ns、MeasureCached 31ns、PointerMove 608ns、
PartialRepaint(1/101 脏)110µs。
