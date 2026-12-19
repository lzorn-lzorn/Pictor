# Caelum — 引擎无关的 UI 框架

基于 `docs/UI系统设计方案.md` 规格与 `src/engine/__ui` 参考实现收编重建。
**不绑定引擎**:Pictor 引擎(editor 等)将基于本库构建,经下述两个接缝接入。

## 两个接缝(引擎接入点)

1. **渲染**:实现 `caelum::ui::IUIRenderer`(`public/caelum/ui/IRenderer.hpp`),
   注入 `UiRoot::frame()` 产出的 `UIDrawList`。UI 内核不依赖任何 GPU/RHI。
2. **输入**:引擎把平台事件翻译为 `caelum::ui::UiPointerEvent/UiKeyEvent/UiTextEvent`
   (`public/caelum/ui/Events.hpp`),调用 `UiRoot::process*Event` 注入。

## 目录结构

```
public/caelum/Core/      引擎无关基础件: 数学/颜色/委托/字符串驻留/错误
public/caelum/ui/        UI 公共面: 类型/控件树/布局/绘制记录/路由/门面
public/caelum/ui/widgets/ 标准控件
src/                     实现(.cpp)
tests/                   独立测试目标 CaelumTests(零第三方依赖)
```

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
