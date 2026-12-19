# Caelum — 引擎无关的 UI 框架

基于 `docs/UI系统设计方案.md` 规格与 `__ui` 参考实现收编重建。
**不绑定引擎**:Pictor 引擎(editor 等)将基于本库构建,经下述两个接缝接入。

## 两个接缝(引擎接入点)

1. **渲染**:实现 `caelum::ui::IUIRenderer`(`IRenderer.hpp`),
   注入 `UiRoot::frame()` 产出的 `UIDrawList`。UI 内核不依赖任何 GPU/RHI。
2. **输入**:引擎把平台事件翻译为 `caelum::ui::UiPointerEvent/UiKeyEvent/UiTextEvent`
   (`Events.hpp`),调用 `UiRoot::process*Event` 注入。

## 目录结构

```
(本目录)                对外文件(无论 .cpp/.hpp): 基础件/类型/控件树/布局/
                        绘制记录/路由/门面/标准控件 —— 经 <caelum/...> 前缀包含
impl/                   内部实现
tests/                  独立测试目标 CaelumTests(零第三方依赖)
```

约定:按**语义**划分(对外 vs 内部),不按文件类型划分 —— 对外的 .cpp 放本目录,
内部的 .hpp 放 impl/。

## 关键设计(与设计文档 §1–§5 对应)

- 保留模式控件树:容器经 Slot 独占子控件,`takeChild` 是脱离的唯一途径;
- 失效位标记 + 归一化 + 沿父链传播,帧循环消费;测量缓存按(约束 + 版本)命中;
- 路由:目标→冒泡 + 显式指针捕获;悬停链 diff 固定缓冲零分配;焦点/模态/拖拽阈值;
- 悬空引用防护:树结构变更置 TreeDirty(事件入口惰性校验)+ 控件销毁即时清缓存;
- 稳态合同:静态 UI 稳态零重建(`frame()` 返回 false)、零分配(测试执法)。

## 构建

```
cmake -DPICTOR_BUILD_TESTS=ON .. && cmake --build . --target CaelumTests
```
