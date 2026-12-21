# pictor.ui/1 — UI 描述文件格式(JSON)规范

本文档描述 caelum UI 描述文件(如 `src/game/ui/MainMenu.ui.json`)的全部规则。
解析链: JSON 文本 → SerdeADT(中间结果) → UiLoader(查注册表 + 字段表) → 控件树。

## 1. 顶层结构

```json
{ "schema": "pictor.ui/1", "root": { 节点 } }
```

- `schema` 可省略; 非 `"pictor.ui/1"` 时告警并继续(前向兼容)。
- `root` 必须存在且为对象, 否则整体加载失败。

## 2. 节点结构(递归)

```json
{ "type": "Button", "id": "btnStart", "slot": { ... }, "children": [ ... ], ...其余为字段 }
```

| 键 | 含义 | 规则 |
|---|---|---|
| `type` | 控件类型名(必填) | 必须已注册; 未知类型 → 该节点跳过 + 告警(root 未知 → 整体失败) |
| `id` | 字符串名 | 全局 intern, 供宿主代码 `findById(intern("..."))` 定位 |
| `slot` | 该节点在**父容器**里的布局参数 | 用**父类型的插槽字段表**解析(见 §5); 在挂接后才应用 |
| `children` | 子节点数组 | 递归建树; 单子容器(Panel/Button/TextWidget/ImageWidget)只收 1 个, 多余丢弃 + 告警 |
| 其他键 | 字段 | 先匹配**通用字段表**, 再匹配**类型字段表**(见 §3/§4); 都未命中 → 告警"未知字段(前向兼容, 已忽略)" |

加载顺序(固定): 建控件 → 赋 id → 通用字段 → 类型字段 → children 递归 + 挂接 → 按父类型插槽表应用 slot。
字段 setter 的校验异常(如负数圆角)转为告警, 不毁整棵树。

## 3. 通用字段(所有类型可用)

| 字段 | 值 | 说明 |
|---|---|---|
| `visibility` | 枚举名 | `visible` / `hidden` / `collapsed`(折叠 = 不参与布局) |
| `enabled` | 布尔 | 交互开关 |
| `opacity` | 数字 0..1 | 整体透明度(继承乘法) |
| `acceptEvents` | 布尔 | false 时事件穿透 |
| `focusable` | 布尔 | 可否获焦 |
| `enableOuterRender` | 布尔 | 允许绘制出自身边界 |
| `renderTransform` | 对象 | `{ "scale":[x,y], "rotation":弧度, "translation":[x,y], "pivot":[x,y] }`, 子键均可省略 |

## 4. 类型字段表(按 type)

### Canvas — 无自有字段(画布: 自由锚点布局)
### FlexBox / HBox / VBox
| 字段 | 值 |
|---|---|
| `direction` | `row` / `rowReverse` / `column` / `columnReverse`(HBox 默认 row, VBox 默认 column, 仍可覆盖) |
| `mainAxisAlignment` | `start` / `center` / `end` / `spaceBetween` / `spaceAround` / `spaceEvenly` |
| `crossAxisAlignment` | `start` / `center` / `end` / `stretch` |
| `overflow` | `clip` / `shrink` |
| `spacing` | 数字 |

### Button
| 字段 | 值 |
|---|---|
| `background` / `hover` / `pressed` / `disabled` | 颜色 [r,g,b,a] |
| `border` | 颜色 |
| `borderThickness` | 数字(>0 才画描边) |
| `cornerRadius` | 数字 |
| `padding` | EdgeInsets(见 §6) |

### Panel(半透明衬底, 单子容器, 不响应交互建议 acceptEvents=false)
| 字段 | 值 |
|---|---|
| `background` | 颜色(支持 alpha 半透明) |
| `cornerRadius` | 数字 |

### TextWidget
| 字段 | 值 |
|---|---|
| `text` | 字符串(UTF-8) |
| `fontPath` | 字符串(预留; 当前文字子系统走系统字体回退链, 不读此字段) |
| `color` | 颜色 |
| `fontSize` | 数字(像素) |
| `maxWidth` | 数字(>0 自动换行) |
| `enableTextOuter` | 布尔 |

### ImageWidget
| 字段 | 值 |
|---|---|
| `size` | [w,h](置零/省略 = 图片原生尺寸) |
| `position` | [x,y](内容在控件内的偏移) |
| `fillMode` | `stretch` / `repeat` / `center` |
| `sourceUV` | [u,v,w,h](归一化 0..1 图集子区) |
| `clipToBounds` | 布尔(默认 true) |

> 图片**像素数据**无文件路径字段——由宿主代码注入(`setImage`); 空图不绘制, 尺寸为 0。

## 5. 插槽(slot)字段 —— 关键规则

`slot` 的合法字段集合由**父容器类型**决定(与子控件类型无关), 用错只会告警、被忽略:

| 父容器 | 可用字段 |
|---|---|
| Canvas | `position`[x,y], `size`[w,h], `alignment`[x,y](0..1 轴心), `rotation`(弧度), `zOrder`(整数, 大者后画/先命中), `anchors`{min:[x,y], max:[x,y]}(归一化; min==max 为固定轴, 不等为拉伸轴), `offsets`{start:[x,y], end:[x,y]}(只对拉伸轴生效), `layout`(16 预设名, 见 §6), `autoSize`(布尔, 按内容定尺寸) |
| FlexBox / HBox / VBox | `flexGrow`, `flexBasis`, `flexShrink`(数字), `alignSelf`(交叉轴枚举名), `margin`(EdgeInsets) |
| Panel / Button / TextWidget / ImageWidget(单子容器) | `padding`(EdgeInsets), `horizontalAlignment`(`start`/`center`/`end`/`fill`), `verticalAlignment`(同上), `layoutEnabled`(布尔) |

注意:
- `layout` 预设会**整包覆盖** Layout(锚点/轴心/位置/尺寸)。若还要覆盖 `position`/`size`, 必须把 `layout` 写在它们**前面**(JSON 键序即应用序)。
- 固定轴(锚点 min==max)用 `position`+`size`; 拉伸轴用 `offsets`; 两者互斥生效。
- 叶插槽未配置布局时, 子控件**填满父内容区**(ContentWidget 单子语义)。
- `zOrder` 仅在 Canvas 直系子级间有意义。

## 6. 值格式(JSON → C++ 类型)

| 类型 | JSON 写法 |
|---|---|
| 数值/布尔/字符串 | 原生 number / bool / string |
| Vec2f(位置/尺寸/缩放) | `[x, y]`(精确 2 个元素) |
| 颜色 | `[r, g, b, a]`(精确 4 个, 0..1 线性) |
| Rect(sourceUV) | `[x, y, w, h]` |
| EdgeInsets(padding/margin) | `{ "l":0, "t":0, "r":0, "b":0 }` 或 `[l, t, r, b]` |
| anchors | `{ "min":[x,y], "max":[x,y] }` |
| offsets | `{ "start":[x,y], "end":[x,y] }` |
| renderTransform | `{ "scale":[x,y], "rotation":r, "translation":[x,y], "pivot":[x,y] }` |
| 枚举 | camelCase 名字串, 大小写敏感(见 §3/§4/§5 各表) |
| layout 预设 | `topLeft` `topCenter` `topRight` `centerLeft` `center` `centerRight` `bottomLeft` `bottomCenter` `bottomRight` `stretchTop` `stretchCenter` `stretchBottom` `stretchLeft` `stretchMiddle` `stretchRight` `stretchAll` |

## 7. 加载行为与边界

- 数组长度/类型不符、枚举名未知、数值非法 → 该字段**告警并忽略**(路径形如 `root.children[0].slot.anchors`)。
- 未知字段 → 告警保留(前向兼容: 旧资产可被新加载器读取)。
- 上限: 树深 64、节点总数 4096, 超出跳过 + 告警。
- **未入描述文件(由宿主代码承担)**: 样式继承/类、动画系统、数据绑定、事件接线(宿主 `click().subscribe`)、图片像素数据、字体文件加载、文字光栅化。

## 8. 添加新字段(3 步, 零宏)

1. 控件类加成员 + setter;
2. [UiWidgetRegistry.cpp](../src/caelum/impl/UiWidgetRegistry.cpp) 对应字段表加一行 `field<Class, &Class::setX>("x")`(或 `fieldValue` 按值传递);
3. JSON 立即可用(复合字段可手写 apply 函数 + `FieldSpec{"name", &applyX}`)。
