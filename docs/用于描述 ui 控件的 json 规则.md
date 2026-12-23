# Insight
## 控制台行为

```bash
# 显示用法:
Insight --help
# output:

# 显示版本号
Insight --version
# output:
# 0.1.0

# 打开对应的文件, 支持多个文件
Insight -f "file1.txt" "file2.png"
# output:
# 打开 Insight 窗口, 并显示 file1.txt 和 file2.png 的视图, 默认显示视图为从左到右第一个
# 左侧目录界面无目录

# 打开对应的目录, 不支持多个目录, -f 搜索从这些目录开始
# 但是即便不设置, 不同系统有指定不同的默认目录
Insight -d "directory"
# output:
# 打开 Insight 窗口, 不显示任何文件视图
# 左侧目录界面为 -d 打开的目录, "directory"
```

# 基于 json 的控件描述
每一个 json 配置文件相当于一个程序中的 window, 其中包含了 window 本身的描述信息. 以及
控件树本身的描述. 即
```
{
    "version": 1,                     // 格式版本号, 见"加载与校验规则"
    "schema": {                       // 窗口自身的元数据描述
        // ...
    },
    "root": {                         // 控件树根节点, 是一个普通控件对象
        // ...
    }
}
```
由于 JSON 是名称驱动的: 解析器可能通过反射在运行时生成, 用字符串直接生成类与枚举成员,
因此名字必须与代码里的类型名逐字符一致. 所以键值使用 snake-case 格式的名字. 如果在代
码里没有对应的名字, 则会被忽略.

## 窗口自身的元数据描述
其中, `schema` 中有以下字段
```
{
    "schema": {
     	// TODO 这里真的需要吗? 代码里就有 id
        // "name": "main-window",// 窗口唯一标识(注册表键), 供代码查找,
        "title": "Insight",      // 标题栏显示文本; 可被代码在运行时覆盖

        // 大小相关设置
        "size": [1920, 1080],    // 初始窗口大小, px (x, y); 字段缺省时由引擎决定
        "position": [0, 0],      // 初始窗口位置, px; 字段缺省时由引擎居中
        "min-size": [640, 480],  // 最小尺寸, px; [0,0] 表示不限制
        "max-size": [0, 0],      // 最大尺寸, px; [0,0] 表示不限制
        "zorder": 1,             // 全局 Z 序, 数值越大越靠上, 允许负值
        "minimizable": true,     // 是否可以最小化, 即有没有最小化按钮
        "maximizable": true,     // 是否可以最大化, 即有没有最大化按钮
        "fullscreen": false,     // 是否全屏窗口, 是则 size/decorated 无效
        "resizable": true,       // 是否可变大小

        // 交互相关设置
        "moveable": false,       // 窗口是否可以拖动
        "modal": false,          // 是否模态窗口: 创建后强制获得焦点并阻塞其他窗口, 无视 focusable
        "closable": true,        // 是否可关闭, 即有没有关闭按钮
        "focusable": true,       // 是否可获得焦点
        "active": true,          // 是否接受事件
        "always-on-top": false,  // 是否始终置顶

        // 命中测试区域(无边框自绘窗口的非客户区模拟; 窗口本地坐标, px):
        //   缺省(未写此键) = 整个窗口为普通区域(HitTestable 保持 true, 事件进入窗口内路由);
        //   false           = 整个窗口不命中(穿透语义, 等效 HitTestable = false);
        //   { ... }         = 显式区域:
        //       "drag":         可拖动区域矩形列表 [[x, y, w, h], ...], 按下即拖动整窗;
        //       "resize-border": 沿窗口四边/四角的 resize 带宽度, px; 0 表示无.
        "hittest-area": {
            "drag": [[0, 0, 1920, 1080]],
            "resize-border": 8
        },

        // 渲染相关设置
        "transparent": false,   // 是否透明窗口
        "visible": true,        // 创建后是否立即显示
        "decorated": true,      // 是否带有系统边框
        "opacity": 1.0,         // 窗口整体不透明度 0..1(与 transparent 的像素 alpha 不同, 为整窗合成 alpha)
        "aspect-ratio": [0, 0], // 宽高比约束 [min, max]; [0, 0] 表示不限制
        "icon": "icon.png",     // 窗口图标(图片资产名或相对路径; 缺省为引擎默认图标; 解码失败忽略)

        // 子窗口
        // workspace, child-windows, owned-windows 不是运行时信息
        "workspace": "windows", // 子窗口文件的搜索根目录; 缺省为当前 ui 文件所在目录
        "child-windows": [],    // 子窗口文件相对路径(相对 workspace); 仅文件名时在根目录查找, 不递归
        "owned-windows": [],    // 持有窗口文件相对路径; 规则同上
        "child-default-position": [0, 0],   // 子窗口被创建时的相对坐标, px
        "owned-default-position": [0, 0],   // 被持有窗口被创建时的相对坐标, px

        // 子窗口布局: 当新的子窗口被创建时, 其默认的位置(枚举 ChildrenLayout):
        // None:                   就放在 child-default-position
        // DontCare:               交给引擎自己决定
        // FlexHorizontalLeft:     放在上一个被创建子窗口的左边,  size.y = 父窗口的 size.y
        // FlexHorizontalRight:    放在上一个被创建子窗口的右边,  size.y = 父窗口的 size.y
        // FlexVerticalTop:        放在上一个被创建子窗口的上面,  size.x = 父窗口的 size.x
        // FlexVerticalBottom:     放在上一个被创建子窗口的下面,  size.x = 父窗口的 size.x
        // TilingHorizontalLeft:   网格布局, 水平向左延伸, 一行排满后换行
        // TilingHorizontalRight:  网格布局, 水平向右延伸, 一行排满后换行
        // TilingVerticalTop:      网格布局, 垂直向上延伸, 一列排满后换列
        // TilingVerticalBottom:   网格布局, 垂直向下延伸, 一列排满后换列
        // Tiling* 的格子数量根据父窗口大小与当前显示的子窗口数量自动计算, 保证永远不会被裁剪
        "children-layout": "DontCare",

        // 窗口级事件: 值为注册的处理器 id(见"命名与类型映射规则"的注册表键类)
        // TODO: 这里应该如何处理? 这里好像不应该直接写函数名
        "events": {
            "on-open": "handler-id",
            "on-close": "handler-id",
            "on-focus": "handler-id",
            "on-blur": "handler-id",
            "on-resize": "handler-id",
            "on-move": "handler-id",
            "on-drop-file": "handler-id"
        }
        // 注: 底层 GenericWindow 的窗口级事件全集更丰富(on-enter/on-leave/
        // on-fullscreen-change/on-dpi-change/on-pixel-size-change/
        // on-safe-area-change/on-keyboard-insets-change/on-move-begin/
        // on-move-end/on-resize-begin/on-resize-end 等, 经代码
        // setWindowEventHandler 订阅); 本表(events 键)尚未逐项映射, 待 UI 层
        // 事件表补齐.
    }
}
```
子窗口和持有窗口 如果两个窗口互为父子关系: 子窗口的渲染范围不能超过父窗口, 超过则会被
剪裁. 子窗口有独立的事件路由, 焦点机制, 其 Z 序在父窗口内部比较; 如果两个窗口互为持有
关系: 被持有者的生命周期被持有者绑定, 当持有者被关闭时被持有者也会被关闭, 但是在空间上
不会被剪裁, 同时在 Z 序上永远在持有者上面(其全局 zorder 强制为持有者 zorder + 1, 不
接受配置

## 控件树与公共属性
`root` 及所有 `children` 元素都是控件对象. 每个控件对象除 `type` 外, 支持以下公共属性:

```
{
    "type": "TextBlock",                 // 必需: 控件类型名(WidgetType 域, PascalCase)
    "slot": {                            // 布局参数, 由父容器类型决定其格式; slot 必须带 type
        "type": "CanvasSlot"
    },
    "name": "widget-id",                 // 控件名: 建议窗口内唯一, 供运行时查找
    "visible": true,                     // 是否渲染; false 时不渲染、不参与命中测试, 但仍占据布局空间
    "active": true,                      // 是否接受事件(false ≈ 禁用: 不参与命中与焦点)
    "moveable": false,                   // 是否可被拖动(设计期自由摆放场景)
    "allow-clip": true,                  // 是否允许被父容器/窗口裁切
    "tab-order": 0,                      // Tab 焦点遍历顺序, 按值升序; 0 表示按树序自动
    "render-transform": {                // 渲染变换: 只影响绘制, 不影响布局与命中测试
        "translation": [0, 0],           // 平移, px
        "scale": [1, 1],                 // 缩放倍率(可负, 实现镜像)
        "rotation": 0.0,                 // 旋转, 弧度
        "pivot": [0.5, 0.5]              // 变换中心, 自身归一化坐标
    }
}
```
**变换顺序**: 先绕 `pivot` 缩放/旋转, 再平移 `translation`; 渲染时再叠加 `slot` 得到
的位置.

**命中测试**: 按 `zorder` 从高到低、同 zorder 按树的后序遍历顺序; `visible=false` 或
`active=false` 的控件不参与命中.

可见性语义说明: `visible=false` 只是不画, 不命中, 仍占布局空间; 需要"完全不占位"的
collapsed 语义见"修订记录与已知缺口".

## Slot
不同父容器要求不同格式的 slot. 与控件同理, **slot 对象必须显式携带 `type`**(PascalCase), 解析器据此校验与父容器的兼容性(原设计依赖父类型推断, 无法在解析期校验, 且不利于反射):

| 父容器 | 子控件 slot 类型 |
|---|---|
| `CanvasPanel` | `CanvasSlot` |
| `HorizontalBox` / `VerticalBox` / `LinearPanel` | `FlexibleSlot` |
| `SizeBox` / `ScaleBox` / `SafeZone` / `Border` / `ScrollBox` | `LeafSlot` |
| `Grid` | `GridSlot` |
| `StackPanel` | `StackSlot` |

slot 类型与父容器不匹配 -> 加载错误;

### CanvasSlot
对应父级: CanvasPanel

```
{
    "type": "TextBlock",
    "slot": {
        "type": "CanvasSlot",
        "anchors": {                   // 归一化锚点, 相对父容器内容矩形; 允许小于 0 或大于 1(越界绘制)
            "min": [0.5, 0.5],
            "max": [0.5, 0.5]
        },
        "position": [0, 0],            // pivot 点相对锚点 base-min 的偏移, px
        "size": [0, 0],                // 尺寸, px; 分量为 0 表示该方向取控件固有尺寸
        "pivot": [0.5, 0.5],           // 自身对齐点/旋转中心, 归一化
        "rotation": 0.35,              // 旋转, 弧度, 绕 pivot
        "zorder": 0,                   // 同级 Z 序, 越大越靠上
        "offsets": { "start": [0, 0], "end": [0, 0] },   // 拉伸方向的边距, px(见下)
        "layout": "Center"             // 预设: 只是 anchors/pivot 的快捷方式
    }
}
```

布局计算规则(引擎按此顺序求值):

1. `base-min = parent-min + anchors.min ⊙ parent-size`, `base-max = parent-min + anchors.max ⊙ parent-size`;
2. **点锚点**(`min == max`): 尺寸 = `size` 分量大于 0 取之, 否则取控件固有尺寸(文本按字形、图片按像素); 位置 = `base + position - size ⊙ pivot`, 即 pivot 落在 `base + position` 处;
3. **拉伸锚点**(`min != max`): 拉伸方向的尺寸 = `(base-max - base-min) - offsets.start - offsets.end`, 位置 = `base-min + offsets.start`(此时 `size` 在该方向无效); 非拉伸方向仍按第 2 条;
4. `rotation` 绕 pivot 旋转最终矩形; `zorder` 只参与同父级内的命中排序.

`layout` 预设与显式字段的优先级: 显式给出的 `anchors`/`pivot` 覆盖预设; 未显式给出时按预设填充; `layout` 缺省为 `TopLeft`. 原设计里 `alignment` 与 `pivot` 两处描述同一概念, 已统一为 `pivot`; 原 `auto-size` 与拉伸预设的尺寸语义冲突, 已并入 `size` 的"0 = 固有尺寸"约定.

layout 有以下取值:

| 预设名 | anchors (min -> max) | pivot | 含义 |
| `TopLeft` | (0,0) -> (0,0) | (0,0) | 固定于左上角, 按自身尺寸展开 |
| `TopCenter` | (.5,0) -> (.5,0) | (.5,0) | 顶部水平居中 |
| `TopRight` | (1,0) -> (1,0) | (1,0) | 固定于右上角 |
| `CenterLeft` | (0,.5) -> (0,.5) | (0,.5) | 左侧垂直居中 |
| `Center` | (.5,.5) -> (.5,.5) | (.5,.5) | 正中央 |
| `CenterRight` | (1,.5) -> (1,.5) | (1,.5) | 右侧垂直居中 |
| `BottomLeft` | (0,1) -> (0,1) | (0,1) | 固定于左下角 |
| `BottomCenter` | (.5,1) -> (.5,1) | (.5,1) | 底部水平居中 |
| `BottomRight` | (1,1) -> (1,1) | (1,1) | 固定于右下角 |
| `StretchTop` | (0,0) -> (1,0) | (.5,0) | X 拉伸满宽, Y 钉在顶部 |
| `StretchCenter` | (0,.5) -> (1,.5) | (.5,.5) | X 拉伸满宽, Y 垂直居中 |
| `StretchBottom` | (0,1) -> (1,1) | (.5,1) | X 拉伸满宽, Y 钉在底部 |
| `StretchLeft` | (0,0) -> (0,1) | (0,.5) | Y 拉伸满高, X 钉在左侧 |
| `StretchMiddle` | (.5,0) -> (.5,1) | (.5,.5) | Y 拉伸满高, X 水平居中 |
| `StretchRight` | (1,0) -> (1,1) | (1,.5) | Y 拉伸满高, X 钉在右侧 |
| `StretchAll` | (0,0) -> (1,1) | (.5,.5) | 双向拉伸铺满父容器 |

### FlexibleSlot
对应父级: HorizontalBox, VerticalBox, LinearPanel(原文档提到的 FlexBox 未定义控件, 其语义已由 LinearPanel 承担)

```
{
    "type": "TextBlock",
    "slot": {
        "type": "FlexibleSlot",
        "flex-grow": 1.0,              // 剩余空间放大权重
        "flex-basis": 0.0,             // 基准尺寸, px; 0 表示按内容测量
        "flex-shrink": 1.0,            // 空间不足收缩权重
        "align-self": "Stretch",       // 交叉轴对齐: Auto | Start | Center | End | Stretch; Auto = 继承父容器的 align
        "margin": {                    // 外边距, px
            "left": 0,
            "top": 0,
            "right": 0,
            "bottom": 0
        }
    }
}
```

### LeafSlot
对应父级为"内部只摆一个内容区"的单一布局(SizeBox/ScaleBox/SafeZone/Border/ScrollBox)

```
{
    "type": "TextBlock",
    "slot": {
        "type": "LeafSlot",
        "padding": {                   // 内边距, px
            "left": 0,
            "top": 0,
            "right": 0,
            "bottom": 0
        },
        "horizontal-alignment": "Fill",    // HAlign: Start | Center | End | Fill
        "vertical-alignment": "Center",    // VAlign: Top | Center | Bottom | Fill
        "enable-layout": true              // false 时忽略 padding/alignment, 由子控件自定
    }
}
```

挖掉 padding 之后的内部矩形里, 子控件沿水平/垂直方向怎么摆放, 要不要撑满. `HAlign`/`VAlign` 是共享枚举(见枚举表), 本字段的合法子集如下:

| 取值 | horizontal(水平方向) | vertical(垂直方向) |
| `Start` | 靠左 | — |
| `Top` | — | 靠上 |
| `Center` | 水平居中 | 垂直居中 |
| `End` | 靠右 | — |
| `Bottom` | — | 靠下 |
| `Fill` | 撑满宽度(忽略测量宽) | 撑满高度(忽略测量高) |

```
┌──────────────────────────────┐
│  ← padding 14                │
│  ┌────────────────────────┐  │
│  │ 文字控件(Fill: 宽 = W)  │  │   ← 水平: 撑满整行
│  │        (Center)        │  │   ← 垂直: 在剩余高度里居中
│  └────────────────────────┘  │
│  ← padding 6                 │
└──────────────────────────────┘
```

### GridSlot
对应父级: Grid

```
{
    "type": "TextBlock",
    "slot": {
        "type": "GridSlot",
        "row": 0,          // 起始行, 0-based
        "column": 1,       // 起始列, 0-based
        "row-span": 1,     // 行跨度(向下占几行), 最小 1
        "column-span": 2   // 列跨度(向右占几列), 最小 1
    }
}
```

```
         列0             列1           列2
     ┌─────────┬───────────────────┬─────────┐
行0  │         │<---- 该控件 -----> │ column-span=2: 横跨 2 列
     │         │ (row=0, column=1) │
     ├─────────┼───────────────────┼─────────┤
行1  │         │                   │         │
     └─────────┴───────────────────┴─────────┘
```

### StackSlot
对应父级: StackPanel

```
{
    "type": "TextBlock",
    "slot": {
        "type": "StackSlot",
        "offset": [0, 0],      // 相对父左上偏移, px
        "pivot": [0.5, 0.5],   // 自身对齐点(offset 落在 pivot 处)
        "zorder": 5            // 同级 Z 序, 越大越靠上
    }
}
```

## 基础控件


### 文字块 TextBlock
短文本展示控件; 长文档用 TextView, 编辑用 TextInput/EditorView.

```
{
    "type": "TextBlock",
    "text": "hello world",
    "word-wrap": false,                // 是否按宽度自动换行
    "font-color": { "r": 0, "g": 0, "b": 0, "a": 255 },
    "font-size": 16,                   // 字号, px
    "font": "ui/default",              // 主字体(注册表键或资源路径)
    "rollback-font": "",               // 回退字体
    "font-family": [],                 // 候选字体集合(注册表键数组)
    "background-color": { "r": 0, "g": 0, "b": 0, "a": 0 },
    "line-height": 1.2,                // 行高倍数
    "horizontal-alignment": "Start",   // HAlign 子集: Start | Center | End
    "vertical-alignment": "Center",    // VAlign 子集: Top | Center | Bottom
    "overflow": "Clip"                 // Overflow 子集: Clip | Ellipsis(Scroll 仅长文本控件使用)
}
```

说明: 原设计的 `editable` 与 TextInput 职责重叠(短文本"就地编辑"没有独立语义), 已删除; 原 `overflow=wrap` 与 `word-wrap` 重复表达同一语义, 也已删除, 换行只由 `word-wrap` 控制.

### 图片 Image

```
{
    "type": "Image",
    "source": "textures/icon.png",     // 图片资源路径
    "fit": "Contain",                  // ImageFit: Contain | Cover | Stretch | None
    "tint": { "r": 255, "g": 255, "b": 255, "a": 255 },  // 着色, 白色表示不改变
    "nine-slice": {                    // 九宫格边距, px; 全 0 表示不启用
        "left": 0,
        "top": 0,
        "right": 0,
        "bottom": 0
    },
    "preserve-aspect": true,           // 是否保持宽高比; fit=None 时忽略
    "alt": "",                         // 无障碍/占位文本
    "loading": "Eager",                // ImageLoading: Eager | Lazy
    "on-load": "handler-id",           // 加载完成事件
    "on-error": "handler-id"           // 加载失败事件
}
```

### 环形加载器 RingLoader
轻量旋转指示器, 不带遮罩; 需要"遮罩 + 挡输入"的加载态用 LoadingIndicator.

```
{
    "type": "RingLoader",
    "spinning": true,                  // 是否旋转
    "color": { "r": 255, "g": 255, "b": 255, "a": 255 },
    "thickness": 4,                    // 环线宽, px
    "speed": 1.0,                      // 旋转速度倍率
    "preferred-size": [32, 32]         // 固有尺寸, px; 布局未约束时使用
}
```

### 加载指示器 LoadingIndicator

```
{
    "type": "LoadingIndicator",
    "loading": false,                  // 是否显示加载状态
    "progress": 0.0,                   // 0.0–1.0; indeterminate=true 时忽略
    "indeterminate": true,             // 是否不确定进度
    "text": "",                        // 加载提示文字
    "block-input": true,               // 是否阻挡下层输入(命中测试拦截)
    "overlay-color": { "r": 0, "g": 0, "b": 0, "a": 128 },
    "spinner-size": [32, 32]           // 指示器尺寸, px
}
```

### 超链接 Hyperlink

```
{
    "type": "Hyperlink",
    "text": "链接文字",
    "url": "https://example.com",
    "open-in-new": true,               // 是否新窗口打开
    "underline": true,
    "color": { "r": 0, "g": 102, "b": 204, "a": 255 },
    "hover-color": { "r": 0, "g": 80, "b": 160, "a": 255 },
    "visited-color": { "r": 128, "g": 0, "b": 128, "a": 255 },
    "on-click": "handler-id",          // 点击事件绑定名
    "on-hover": "handler-id",          // hover 事件名
    "on-pressed": "handler-id",
    "on-up": "handler-id"
}
```

### 按钮 Button

```
{
    "type": "Button",
    "text": "确定",
    "icon": "",                        // 图标资源路径, 空表示无图标
    "icon-position": "Left",           // IconPosition: Left | Right | Top | Bottom
    "button-type": "Normal",           // ButtonType: Normal | Primary | Danger
    "repeat": false,                   // 按住是否连续触发 on-click
    "loading": false,                  // 是否显示加载态(按钮内小指示器)
    "on-click": "handler-id",
    "on-hover": "handler-id",
    "on-pressed": "handler-id",
    "on-up": "handler-id"
}
```

### 单选框 RadioButton

```
{
    "type": "RadioButton",
    "group": "quality",                // 同组互斥; 组名为自由字符串
    "value": "high",                   // 该单选框的值(自由字符串, 可重复)
    "checked": false,                  // 初始是否选中
    "label": "高",                     // 显示文字
    "on-change": "handler-id"          // 选中变化事件
}
```

### 下拉框 ComboBox

```
{
    "type": "ComboBox",
    "options": [                       // 选项列表; value 必须唯一, 否则加载校验错误
        { "label": "低", "value": "low" },
        { "label": "中", "value": "mid" },
        { "label": "高", "value": "high" }
    ],
    "selected": ["mid"],               // 当前选中值数组; multi=false 时最多 1 个元素
    "placeholder": "请选择",           // 未选择时占位文字
    "searchable": false,               // 是否可搜索
    "multi": false,                    // 是否多选
    "max-visible-items": 8,            // 下拉列表最多可见项
    "on-change": "handler-id"          // 选择变化事件
}
```

说明: 原设计 `selected` 在 `multi=true` 时类型变为数组, 字符串/数组二义会让反射生成的字段类型不稳定, 已统一为数组.

### 复选框 Checkbox

```
{
    "type": "Checkbox",
    "checked": false,                  // 是否勾选
    "indeterminate": false,            // 是否半选(仅展示态, 下次点击回到未选)
    "label": "启用",                   // 显示文字
    "on-change": "handler-id"          // 勾选变化事件
}
```

### 滑块 Slider

```
{
    "type": "Slider",
    "min": 0,                          // 最小值
    "max": 100,                        // 最大值; 校验要求 min < max
    "value": 50,                       // 当前值; 越界时夹取到 [min,max]
    "step": 1,                         // 步长; 0 表示连续
    "orientation": "Horizontal",       // Orientation: Horizontal | Vertical
    "show-value": true,                // 是否显示当前值
    "continuous": false,               // true: 拖动过程中连续触发 on-change; false: 释放时才触发
    "on-change": "handler-id",         // 值变化事件
    "on-commit": "handler-id"          // 拖动结束(提交)事件
}
```

### 进度条 ProgressBar

```
{
    "type": "ProgressBar",
    "min": 0,
    "max": 100,
    "value": 40,
    "indeterminate": false,
    "orientation": "Horizontal",
    "show-text": true,                 // 是否显示百分比/文本
    "bar-color": { "r": 64, "g": 160, "b": 255, "a": 255 },
    "background-color": { "r": 40, "g": 40, "b": 40, "a": 255 }
}
```

### 输入框 TextInput

```
{
    "type": "TextInput",
    "value": "",                       // 当前文本
    "placeholder": "请输入",           // 占位文字
    "editable": true,                  // 是否可编辑
    "multiline": false,                // 是否多行(多行仍不支持富文本)
    "max-length": 0,                   // 最大长度(字符数); 0 表示不限
    "input-type": "Text",              // InputType: Text | Number | Email | Password; Password 自动启用掩码显示
    "validation": "",                  // 附加校验正则; 空表示不校验; input-type 自带的基础校验优先执行
    "select-all-on-focus": false,      // 获得焦点时是否全选
    "on-change": "handler-id",         // 文本变化事件
    "on-submit": "handler-id"          // 回车/提交事件
}
```

说明: 原设计的 `password` 布尔字段与 `input-type=Password` 的掩码语义重复, 已删除.

## 布局容器

### 画布面板 CanvasPanel

```
{
    "type": "CanvasPanel",
    "children": [],                    // 子控件数组; 子控件 slot 必须使用 CanvasSlot
    "clip-children": true              // 是否裁切超出面板的子控件
}
```

### 水平面板 HorizontalBox

```
{
    "type": "HorizontalBox",
    "spacing": 8,                      // 子控件间距, px
    "justify": "Start",                // Justify: Start | Center | End | SpaceBetween | SpaceAround
    "align": "Stretch",                // Align: Start | Center | End | Stretch
    "wrap": false,                     // 是否允许换行
    "children": []                     // 子控件数组; 子控件 slot 必须使用 FlexibleSlot
}
```

### 垂直面板 VerticalBox

```
{
    "type": "VerticalBox",
    "spacing": 8,
    "justify": "Start",
    "align": "Stretch",
    "wrap": false,
    "children": []
}
```

说明: 原设计 HorizontalBox 与 VerticalBox 的 `align` 默认值不一致(center vs stretch), 已统一为 `Stretch`, 需要居中时显式声明.

### 线性面板 LinearPanel

```
{
    "type": "LinearPanel",
    "orientation": "Horizontal",       // Orientation: Horizontal | Vertical
    "spacing": 8,
    "justify": "Start",
    "align": "Stretch",
    "wrap": false,
    "children": []
}
```

说明: HorizontalBox/VerticalBox 是 LinearPanel 固定 orientation 的特化, 实现上复用同一套布局; 原 FlexibleSlot 注释里出现的 FlexBox 未定义, 其语义由本控件承担.

### 网格面板 Grid

```
{
    "type": "Grid",
    "row-definitions": [               // 行定义; 空数组 = 按内容自动推导(等效于全部 Auto)
        { "mode": "Auto" },                    // Auto: 按行内内容的测量高度
        { "mode": "Fixed", "size": 40 },       // Fixed: 固定高度, px
        { "mode": "Star", "weight": 1.0 }      // Star: 按权重均分剩余空间
    ],
    "column-definitions": [],          // 列定义, 结构与行定义相同
    "row-gap": 8,                      // 行间距, px
    "column-gap": 8,                   // 列间距, px
    "children": []                     // 子控件数组; 子控件 slot 必须使用 GridSlot
}
```

说明: 原设计的 `rows`/`columns`(0 表示自动)与 `auto-rows`/`auto-columns`(auto|fixed|star)是两套重叠的机制, 且 `Fixed` 无法表达"固定到多少", 已合并为行/列定义数组; 行/列号越界、span 越界、单元格重叠均为加载校验错误.

### 覆盖层面板 StackPanel

```
{
    "type": "StackPanel",
    "children": []                     // 子控件数组; 子控件 slot 必须使用 StackSlot
}
```

### 尺寸框 SizeBox

```
{
    "type": "SizeBox",
    "width": 0,                        // 固定宽, px; 0 表示不约束
    "height": 0,                       // 固定高, px; 0 表示不约束
    "min-width": 0,                    // 最小宽, px
    "min-height": 0,                   // 最小高, px
    "max-width": 0,                    // 最大宽, px; 0 表示不限
    "max-height": 0,                   // 最大高, px; 0 表示不限
    "children": []                     // 通常 0..1 个子控件; slot 使用 LeafSlot
}
```

### 缩放框 ScaleBox

```
{
    "type": "ScaleBox",
    "scale": [1.0, 1.0],               // 缩放比例 x/y
    "stretch": "None",                 // ScaleStretch: None | Uniform | Fill
    "stretch-direction": "Both",       // StretchDirection: Both | Horizontal | Vertical
    "children": []                     // 通常 0..1 个子控件; slot 使用 LeafSlot
}
```

### 安全区 SafeZone

```
{
    "type": "SafeZone",
    "insets": {                        // 安全区内边距, px
        "left": 0,
        "top": 0,
        "right": 0,
        "bottom": 0
    },
    "children": []                     // slot 使用 LeafSlot
}
```

### Border

```
{
    "type": "Border",                  // 原设计为小写 "border", 已修正
    "border-width": 1,                 // 边框宽度, px
    "border-color": { "r": 255, "g": 255, "b": 255, "a": 255 },
    "corner-radius": 0,                // 圆角半径, px
    "padding": {                       // 内容区内边距, px
        "left": 0,
        "top": 0,
        "right": 0,
        "bottom": 0
    },
    "children": []                     // 通常 0..1 个子控件; slot 使用 LeafSlot
}
```

### 滚动容器 ScrollBox
原设计只定义了 ScrollSlot 却没有定义 ScrollBox 控件, 且 ScrollSlot 与 LeafSlot 字段完全相同 —— 已删除 ScrollSlot, 滚动容器统一使用 LeafSlot, 并在此补齐 ScrollBox:

```
{
    "type": "ScrollBox",
    "scroll-mode": "Vertical",         // ScrollMode: Vertical | Horizontal | Both
    "show-scrollbar": true,            // 是否显示滚动条
    "scrollbar-position": "Right",     // ScrollbarPosition: Right | Left
    "smooth-scroll": true,             // 是否平滑滚动
    "scroll-step": 48,                 // 滚轮单步滚动距离, px
    "children": []                     // 通常 0..1 个子控件; slot 使用 LeafSlot
}
```

## 虚拟化容器

### 模板与数据绑定

`ListView`/`TileView` 的 `item-template` 是**模板引用**: 注册的模板 id 或 `.ui` 片段路径. 模板内文本类字段(`text`/`label`/`placeholder` 等)支持 `"${field.path}"` 占位符绑定数据项字段, 例如模板里 `"text": "${name}"` 表示取数据项的 `name` 字段; 未匹配的路径渲染为空串. 绑定是纯字符串替换, 不做表达式求值. `items` 只是静态初始数据, 运行时数据一律由代码 API 注入(数据源、增量更新、选择状态不经过 json).

### ListView: 虚拟化列表

```
{
    "type": "ListView",
    "items": [],                       // 静态初始数据项(对象数组); 运行时数据由 API 注入
    "item-template": "list-item",      // 列表项模板 id 或 .ui 片段路径
    "item-height": 0,                  // 固定项高, px; 0 表示变高列表(按 estimated-item-height 虚拟化)
    "estimated-item-height": 32,       // 估算项高, px; 用于虚拟化布局
    "orientation": "Vertical",         // Orientation: Vertical | Horizontal
    "selection-mode": "Single",        // SelectionMode: None | Single | Multiple
    "overscan": 4,                     // 视口外预渲染项数
    "on-item-click": "handler-id",     // 项点击事件
    "on-selection-change": "handler-id" // 选择变化事件
}
```

### TileView: 瓦片网格列表

```
{
    "type": "TileView",
    "items": [],
    "item-template": "tile-item",
    "tile-size": [128, 128],           // 瓦片尺寸, px
    "columns": 0,                      // 固定列数; 0 表示按可用宽度自动
    "spacing": 8,                      // 瓦片间距, px
    "selection-mode": "Single",
    "on-item-click": "handler-id"
}
```

说明: 原设计 `auto-columns` 与 `columns=0` 表达同一语义, 已删除前者.

### TreeView: 树形列表

```
{
    "type": "TreeView",
    "nodes": [                         // 静态初始树; 运行时数据由 API 注入
        {
            "id": "root",              // 节点唯一 ID(自由字符串); 树内必须唯一, 否则加载校验错误
            "label": "根",             // 显示文字
            "expanded": true,          // 该节点初始是否展开; 与 expanded-keys 并存时以节点声明为准
            "children": []             // 子节点数组, 结构同上
        }
    ],
    "indent": 16,                      // 每级缩进, px
    "expanded-keys": [],               // 默认展开的节点 ID 数组
    "selection-mode": "Single",        // SelectionMode: None | Single | Multiple
    "on-expand": "handler-id",         // 展开/折叠事件
    "on-select": "handler-id"          // 选择事件
}
```

## 媒体视图

### ViewPort

```
{
    "type": "Viewport",
    // 公共属性 slot / name / visible / active / moveable / allow-clip / render-transform 沿用前文.
    // 本控件为叶子控件, 不包含 UI 子控件; 需要叠加 UI 时用 StackPanel 包裹.

    "scene": "scenes/main.scene",      // 场景资源路径或场景节点 ID
    "camera": "main-camera",           // 相机节点 ID 或相机资源路径

    "camera-mode": "Perspective",      // CameraMode: Perspective | Orthographic
    "fov": 60.0,                       // 透视相机垂直视场角, 度; Orthographic 时忽略
    "ortho-size": 10.0,                // 正交相机半高, 世界单位; Perspective 时忽略
    "near-clip": 0.1,                  // 近裁剪面, 世界单位
    "far-clip": 1000.0,                // 远裁剪面, 世界单位
    "aspect": 0.0,                     // 宽高比; 0 表示自动跟随控件尺寸

    "render-target-mode": "Auto",      // RenderTargetMode: Auto = 视口自身尺寸; Named = 使用 render-target 指定的目标
    "render-target": "",               // 渲染目标资源名; 仅 render-target-mode=Named 时使用
    "resolution-scale": 1.0,           // 渲染分辨率缩放, 1.0 为原生分辨率
    "msaa": 4,                         // 多重采样抗锯齿: 0 | 2 | 4 | 8

    "background": {                    // 视口背景: 嵌套判别联合, 其 type 在 background 字段域内解析
        "type": "Color",               // BackgroundType: Color | Skybox | Scene
        "color": {                     // type=Color 时使用
            "r": 0,
            "g": 0,
            "b": 0,
            "a": 255
        },
        "skybox": "",                  // type=Skybox 时使用, 天空盒资源路径
        "scene": ""                    // type=Scene 时使用, 背景场景资源路径
    },

    "environment": "env/default.env",  // 环境资源: IBL/雾/环境光等
    "lights": [],                      // 附加灯光节点 ID 数组; 空表示仅使用场景灯光

    "post-process": {                  // 后处理
        "enabled": true,               // 是否启用后处理
        "tone-mapping": "Aces",        // ToneMapping: None | Reinhard | Aces
        "exposure": 1.0,               // 曝光倍率
        "bloom": {                     // 泛光
            "enabled": false,          // 是否启用泛光
            "threshold": 1.0,          // 泛光阈值
            "intensity": 0.5           // 泛光强度
        }
    },

    "rendering": {                     // 渲染相关开关
        "layer-mask": 1,               // 渲染层掩码, 位掩码
        "culling-mask": 4294967295,    // 剔除层掩码, 位掩码(u32 上限)
        "frustum-culling": true,       // 是否启用视锥剔除
        "show-grid": false,            // 是否显示地面网格
        "show-gizmos": true,           // 是否显示调试 Gizmo
        "wireframe": false,            // 是否线框渲染
        "lod-bias": 1.0,               // LOD 偏置, 1.0 为默认
        "max-draw-distance": 1000.0    // 最大绘制距离, 世界单位; 0 表示不限
    },

    "picking": {                       // 鼠标拾取
        "enabled": true,               // 是否启用拾取
        "layer-mask": 1,               // 可拾取层掩码
        "max-distance": 1000.0,        // 最大拾取距离, 世界单位
        "on-pick": "handler-id",       // 点击拾取事件
        "on-hover": "handler-id"       // 悬停拾取事件
    },

    "camera-control": {                // 相机控制
        "enabled": true,               // 是否启用相机控制
        "mode": "Orbit",               // CameraControlMode: None | Orbit | Fly | FirstPerson | PanZoom
        "speed": 1.0,                  // 移动速度倍率
        "rotate-speed": 1.0,           // 旋转速度倍率
        "pan-speed": 1.0,              // 平移速度倍率
        "zoom-speed": 1.0,             // 缩放速度倍率
        "invert-y": false,             // 是否反转 Y 轴
        "min-distance": 1.0,           // Orbit 最小距离, 世界单位
        "max-distance": 100.0          // Orbit 最大距离, 世界单位
    },

    "input-capture": true,             // 是否捕获鼠标/键盘用于视口交互; 相机控制开启时通常为 true
    "paused": false,                   // 是否暂停场景逻辑/动画; 仍可按 update-mode 渲染
    "update-mode": "Auto",             // UpdateMode: Auto | Always | OnDemand; Auto 按可见性和脏标记更新

    "on-ready": "handler-id",          // 场景/相机就绪事件
    "on-resize": "handler-id",         // 视口尺寸变化事件
    "on-camera-change": "handler-id"   // 相机变化事件
}
```

说明: 原设计 `render-target` 把枚举值("auto")与自由字符串(资源名)混在同一个字段里, 反射无法区分, 已拆为 `render-target-mode` + `render-target` 两个字段.

### VideoView

```
{
    // 公共属性 slot / name / visible / active / moveable / allow-clip / render-transform 沿用前文.
    // VideoView 为叶子控件, 不包含 UI 子控件; 需要叠加控件时用 StackPanel 包裹.
    "type": "VideoView",
    "source": "videos/intro.mp4",        // 视频资源路径或 URL
    "poster": "textures/poster.png",     // 封面图资源路径; 空表示无封面
    "auto-play": false,                  // 是否自动播放
    "loop": false,                       // 是否循环播放
    "muted": false,                      // 是否静音
    "volume": 1.0,                       // 音量, 0.0–1.0
    "playback-rate": 1.0,                // 播放速度倍率
    "start-time": 0.0,                   // 起始播放时间, 秒; 0 表示从头
    "end-time": 0.0,                     // 结束播放时间, 秒; 0 表示播放到结尾
    "show-controls": true,               // 是否显示播放控制条
    "controls-position": "Bottom",       // ControlsPosition: Bottom | Top | Overlay
    "fit": "Contain",                    // ImageFit: Contain | Cover | Stretch | None
    "background-color": { "r": 0, "g": 0, "b": 0, "a": 255 },
    "hardware-acceleration": true,       // 是否启用硬件解码/加速
    "keep-aspect-ratio": true,           // 是否保持视频宽高比
    "on-ready": "handler-id",            // 视频就绪事件
    "on-play": "handler-id",             // 开始播放事件
    "on-pause": "handler-id",            // 暂停事件
    "on-end": "handler-id",              // 播放结束事件
    "on-error": "handler-id",            // 播放错误事件
    "on-time-update": "handler-id"       // 播放进度更新事件
}
```

### AudioView

```
{
    // 公共属性 slot / name / visible / active / moveable / allow-clip / render-transform 沿用前文.
    // AudioView 为叶子控件; 可显示播放控制条或音频波形.
    "type": "AudioView",
    "source": "audio/bgm.ogg",           // 音频资源路径或 URL
    "auto-play": false,
    "loop": false,
    "muted": false,
    "volume": 1.0,
    "playback-rate": 1.0,
    "start-time": 0.0,
    "end-time": 0.0,
    "show-controls": true,               // 是否显示播放控制条
    "show-progress": true,               // 是否显示进度条
    "show-waveform": false,              // 是否显示波形
    "waveform-color": { "r": 64, "g": 160, "b": 255, "a": 255 },
    "waveform-background-color": { "r": 20, "g": 20, "b": 20, "a": 255 },
    "orientation": "Horizontal",         // Orientation: Horizontal | Vertical
    "background-color": { "r": 0, "g": 0, "b": 0, "a": 0 },
    "on-ready": "handler-id",
    "on-play": "handler-id",
    "on-pause": "handler-id",
    "on-end": "handler-id",
    "on-error": "handler-id",
    "on-time-update": "handler-id"
}
```

### TextView
用于显示长篇文本的只读文本视图.

```
{
    // 公共属性 slot / name / visible / active / moveable / allow-clip / render-transform 沿用前文.
    // TextView 为叶子控件, 不包含 UI 子控件; 定位是长篇只读文本视图, 不是输入框.
    // 与 TextBlock 区别: TextBlock 面向短文本; TextView 面向大段/长文档文本,
    // 支持虚拟化渲染、滚动、选择复制、查找高亮、段落排版.
    "type": "TextView",

    // 文本来源
    "text": "",                          // 直接传入的文本内容; 与 text-source 二选一
    "text-source": "",                   // 长文本资源路径/URL; 大文本建议用此字段按需加载
    "encoding": "utf-8",                 // 文本编码(text-source 加载时使用); 自由字符串, 如 utf-8/gbk/utf-16le

    // 只读展示语义: 不提供 editable / read-only 输入语义
    "selectable": true,                  // 是否允许选择文本
    "copyable": true,                    // 是否允许复制选中文本
    "context-menu": true,                // 是否启用右键菜单(复制/全选等)

    // 换行与溢出
    "word-wrap": true,                   // 是否自动换行; false 时水平滚动
    "overflow": "Scroll",                // Overflow: Clip | Ellipsis | Scroll; 长文本通常 Scroll
    "max-lines": 0,                      // 最大显示行数; 0 表示不限

    // 长文本虚拟化/性能
    "virtualized": true,                 // 是否启用虚拟化渲染, 只布局/绘制可见区域
    "overscan-lines": 16,                // 视口外预渲染行数
    "chunk-size": 4096,                  // 文本分块/懒加载块大小, 字符数
    "lazy-load": true,                   // text-source 是否按需分块加载
    "max-cached-lines": 2048,            // 最大缓存已排版行数; 0 表示不限

    // 滚动
    "scrollable": true,                  // 是否允许滚动; 长文本通常 true; overflow=Scroll 时校验要求为 true
    "scroll-mode": "Vertical",           // ScrollMode: Vertical | Horizontal | Both
    "show-scrollbar": true,              // 是否显示滚动条
    "scrollbar-position": "Right",       // ScrollbarPosition: Right | Left
    "smooth-scroll": true,               // 是否平滑滚动
    "auto-scroll-to-end": false,         // 内容追加时是否自动滚到底部
    "scroll-step": 48,                   // 滚轮单步滚动距离, px

    // 段落与行排版
    "line-height": 1.5,                  // 行高倍数
    "paragraph-spacing": 8,              // 段落间距, px
    "first-line-indent": 0,              // 首行缩进, px
    "tab-width": 4,                      // Tab 展开宽度, 空格数
    "preserve-whitespace": false,        // 是否保留连续空白和换行
    "horizontal-alignment": "Start",     // HAlign 子集: Start | Center | End | Justify
    "vertical-alignment": "Top",         // VAlign 子集: Top | Center | Bottom
    "direction": "Ltr",                  // TextDirection: Ltr | Rtl

    // 字体
    "font": "ui/default",                // 主字体
    "rollback-font": "",                 // 回退字体
    "font-family": [],                   // 候选字体集合
    "font-size": 16,                     // 字号, px
    "font-weight": 400,                  // 字重
    "font-color": { "r": 0, "g": 0, "b": 0, "a": 255 },

    // 颜色与内边距
    "background-color": { "r": 0, "g": 0, "b": 0, "a": 0 },
    "selection-color": { "r": 64, "g": 128, "b": 255, "a": 128 },
    "padding": {                         // 内边距, px
        "left": 0,
        "top": 0,
        "right": 0,
        "bottom": 0
    },

    // 查找与高亮
    "search-query": "",                  // 当前查找文本; 空表示未查找
    "highlight-color": { "r": 255, "g": 220, "b": 0, "a": 160 },
    "highlight-all": true,               // 是否高亮全部命中
    "current-match-index": -1,           // 当前命中索引; -1 表示无

    // 锚点/定位
    "anchor": "",                        // 初始定位锚点 ID; 空表示从顶部开始
    "initial-scroll-line": 0,            // 初始滚动到指定行; 0 表示顶部

    // 事件
    "on-ready": "handler-id",            // 文本加载/排版就绪事件
    "on-scroll": "handler-id",           // 滚动事件
    "on-text-selected": "handler-id",    // 文本选择事件
    "on-copy": "handler-id",             // 复制事件
    "on-search-result": "handler-id",    // 查找结果更新事件
    "on-error": "handler-id"             // 文本加载错误事件
}
```

### EditorView
大量文本撰写/编辑视图; 与 TextView 的区别: TextView 只读展示长文本, EditorView 可编辑、具备完整编辑语义.

```
{
    // 公共属性 slot / name / visible / active / moveable / allow-clip / render-transform 沿用前文.
    // EditorView 为叶子控件, 不包含 UI 子控件.
    "type": "EditorView",

    // 文档来源与保存
    "document": "",                      // 文档资源路径/URI; 空表示内存新文档
    "text": "",                          // 初始文本; 与 document 二选一, document 优先
    "encoding": "utf-8",                 // 文档编码(自由字符串)
    "line-ending": "Auto",               // LineEnding: Lf | Crlf | Cr | Auto(按检测结果)
    "read-only": false,                  // 是否只读; true 时禁止编辑但可浏览
    "modified": false,                   // 是否有未保存修改; 通常由编辑器维护, 可作初始值
    "auto-save": false,                  // 是否自动保存
    "auto-save-interval": 30.0,          // 自动保存间隔, 秒
    "max-file-size": 0,                  // 最大可打开文件大小, 字节; 0 表示不限
    "large-file-mode": false,            // 是否启用大文件模式: 关闭部分高亮/折叠以保性能

    // 编辑缓冲与性能
    "virtualized": true,                 // 是否虚拟化渲染可见行
    "overscan-lines": 16,                // 视口外预渲染行数
    "chunk-size": 4096,                  // 文本分块大小, 字符数
    "incremental-layout": true,          // 是否增量排版, 仅重排变化区域
    "max-undo-stack": 1000,              // 撤销栈最大步数; 0 表示不限
    "max-cached-lines": 2048,            // 最大缓存已排版行数; 0 表示不限

    // 光标与选区
    "cursor": {                          // 初始光标位置
        "line": 0,                       // 行号, 0-based
        "column": 0                      // 列号, 0-based; 按字符计
    },
    "selection": null,                   // 初始选区; null 表示无选区(原设计"空对象表示无选区"有歧义, 已明确)
    // 选区结构: { "anchor": { "line": 0, "column": 0 }, "active": { "line": 0, "column": 0 } }
    "multi-cursor": false,               // 是否允许多光标
    "column-selection": false,           // 是否允许列选择/矩形选择
    "select-all-on-focus": false,        // 获得焦点时是否全选
    "cursor-blink": true,                // 光标是否闪烁
    "cursor-blink-interval": 0.5,        // 光标闪烁周期, 秒
    "cursor-width": 2,                   // 光标宽度, px
    "cursor-color": { "r": 255, "g": 255, "b": 255, "a": 255 },

    // 输入与编辑行为
    "editable": true,                    // 是否可编辑
    "input-method": true,                // 是否启用 IME/输入法组合输入
    "overwrite-mode": false,             // 是否覆盖模式; false 为插入模式
    "auto-indent": true,                 // 换行时是否自动缩进
    "indent-size": 4,                    // 缩进宽度, 空格数
    "indent-with-tabs": false,           // 是否用 Tab 缩进
    "tab-width": 4,                      // Tab 显示宽度, 空格数
    "auto-close-brackets": true,         // 是否自动闭合括号/引号
    "auto-pair-quotes": true,            // 是否自动配对引号
    "bracket-matching": true,            // 是否高亮匹配括号
    "trim-trailing-whitespace-on-save": false, // 保存时是否去除行尾空白
    "insert-final-newline": false,       // 保存时是否确保文件末尾换行
    "word-wrap": false,                  // 是否自动换行; false 时水平滚动
    "line-height": 1.4,                  // 行高倍数
    "font": "monospace",                 // 主字体; 编辑器建议等宽字体
    "rollback-font": "",                 // 回退字体
    "font-family": [],                   // 候选字体集合
    "font-size": 14,                     // 字号, px
    "font-weight": 400,                  // 字重

    // 行号与边栏
    "show-line-numbers": true,           // 是否显示行号
    "line-number-width": 0,              // 行号栏宽度, px; 0 表示自动
    "show-gutter": true,                 // 是否显示边栏
    "show-fold-gutter": true,            // 是否显示折叠边栏
    "show-indent-guides": true,          // 是否显示缩进参考线
    "show-whitespace": false,            // 是否显示空白字符
    "highlight-current-line": true,      // 是否高亮当前行
    "current-line-color": { "r": 255, "g": 255, "b": 255, "a": 20 },
    "selection-color": { "r": 64, "g": 128, "b": 255, "a": 128 },
    "background-color": { "r": 30, "g": 30, "b": 30, "a": 255 },
    "font-color": { "r": 220, "g": 220, "b": 220, "a": 255 },
    "padding": {                         // 内边距, px
        "left": 0,
        "top": 0,
        "right": 0,
        "bottom": 0
    },

    // 滚动
    "scrollable": true,                  // 是否允许滚动
    "scroll-mode": "Vertical",           // ScrollMode: Vertical | Horizontal | Both
    "show-scrollbar": true,              // 是否显示滚动条
    "smooth-scroll": true,               // 是否平滑滚动
    "scroll-step": 48,                   // 滚轮单步滚动距离, px

    // 语法高亮与语言服务
    "language": "Plaintext",             // 语言 ID(注册表键, 内置值 PascalCase): Plaintext | Json | Xml | Yaml | Markdown | Cpp | Python | ...
    "syntax-highlighting": true,         // 是否启用语法高亮
    "theme": "Dark",                     // 高亮主题 ID(注册表键, 内置值 PascalCase)
    "highlight-color": { "r": 255, "g": 220, "b": 0, "a": 160 },
    "code-folding": false,               // 是否启用代码折叠
    "folded-ranges": [],                 // 初始折叠区域数组; 元素为 { "start-line": n, "end-line": m }
    "autocomplete": false,               // 是否启用自动补全
    "autocomplete-delay": 150,           // 自动补全触发延迟, 毫秒
    "autocomplete-max-items": 20,        // 补全候选最大数量
    "parameter-hints": false,            // 是否显示参数提示
    "diagnostics": false,                // 是否显示诊断/错误标记
    "lsp-server": "",                    // LSP 服务标识(注册表键); 空表示不启用

    // 查找与替换
    "search-query": "",                  // 当前查找文本
    "replace-query": "",                 // 当前替换文本
    "search-case-sensitive": false,      // 查找是否区分大小写
    "search-whole-word": false,          // 是否全词匹配
    "search-regex": false,               // 是否正则查找
    "highlight-all": true,               // 是否高亮全部命中
    "current-match-index": -1,           // 当前命中索引; -1 表示无

    // 撤销/重做与命令
    "undo-redo": true,                   // 是否启用撤销/重做
    "command-palette": false,            // 是否启用命令面板
    "keybindings": "Default",            // 键位方案 ID(注册表键, 内置值 PascalCase): Default | Vim | Emacs | 自定义注册的方案名

    // 事件
    "on-ready": "handler-id",            // 文档加载/排版就绪事件
    "on-change": "handler-id",           // 文本变化事件
    "on-cursor-change": "handler-id",    // 光标/选区变化事件
    "on-selection-change": "handler-id", // 选区变化事件
    "on-scroll": "handler-id",           // 滚动事件
    "on-save": "handler-id",             // 保存事件
    "on-undo": "handler-id",             // 撤销事件
    "on-redo": "handler-id",             // 重做事件
    "on-search-result": "handler-id",    // 查找结果更新事件
    "on-error": "handler-id"             // 文档加载/保存错误事件
}
```

