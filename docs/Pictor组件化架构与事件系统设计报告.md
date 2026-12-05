# Pictor 组件化引擎:架构与事件系统设计报告

> 范围:引擎组件化总体架构、模块组织与通信、文件通信协议、渲染器与数据模块的边界、
> 以及高性能事件订阅系统的最终设计。
> 本报告整合了多轮设计讨论,并记录了被否决的方案与原因(§8)。

---

## 摘要

- **总体架构**:分层模块化。四层(infra / core / runtime 模块 / 应用),依赖只能向下,
  同层不互相 include,实现藏在 private。
- **组件化落地**:每个模块一个目录 + 一个 CMake target + 一份 `module.json` 清单;
  开发者只链接需要的 target。
- **模块间通信**:显式接口注入为默认,服务注册表管可选依赖,事件总线管通知,
  句柄(GId/RID)管资源引用;渲染器通过**依赖反转 + 提交模型**与关卡/UI/粒子解耦。
- **文件协议**:两层——接口头文件契约(编译期)+ 数据容器协议(TOC/类型化 chunk/版本/
  GId 引用,运行期),后者直接建立在已有 serde/reflect/GId 之上。
- **事件系统**:一个 `EventBus` 类,**运行时创建并绑定创建线程 id**(Debug 断言、
  Release 零成本),是"线程禁锢的调用列表";每事件类型一条静态订阅链表;`emit` 立即、
  `emitDeferred` + `flush()` 延迟释放、`pushInbox` 跨线程(唯一线程安全组件);
  所有权只有值语义一条规则;**不设事件优先级**,顺序由 flush 点与总线结构表达。
- **硬件输入**:完全由本系统承载——连续量(鼠标位移/按键状态)走 input 模块的
  设备状态快照轮询,边缘事件(按键/文本/触摸/热插拔)走专用 input 总线帧首 flush,
  UI 优先路由靠 `consumed` 标志 + 订阅顺序(§7.10)。

---

## 1 目标与设计原则

目标:Pictor 是组件化引擎——渲染、UI、粒子、音频等都是高度模块化的完整组件,
开发者只引入自己需要的部分。

设计纪律(全引擎通用,写进评审规则):

1. **依赖只向下、成环即错**:由 CMake target 图 + 头文件守卫脚本强制,不靠人肉。
2. **同层不互相 include**:横向依赖 = 架构腐烂的开始,横向需求走事件/句柄/服务。
3. **实现藏在 private**:其他模块能看到的只有 public 头(纯接口 + 纯数据类型)。
4. **有具名用例才有机理**:API 的每个参数、每种机制都必须有名字可叫的使用者;
   没有就不存在。防过度设计的第一纪律。
5. **架构决策以数据仲裁**:纳秒目标、队列选型、内联大小,全部由 Bm 基准说了算。
6. **顺序用结构表达,不用数值优先级**:谁先谁后由 flush 点位置、总线数量、
   订阅顺序表达,禁止优先级数字膨胀。
7. **线程安全靠数据禁锢(data confinement)**:对象绑定到创建线程,Debug 断言,
   Release 信任契约;跨线程只有一个队列原语。
8. **事件是数据,不是对象图**:事件内禁止裸指针与 STL 容器,用 GId/句柄/interned id。
9. **稳态零分配**:emit/dispatch 热路径 malloc 计数必须为 0(测试断言)。
10. **协议靠机器执法**:include 白名单、依赖方向、版本兼容全部脚本化检查。

---

## 2 总体架构:分层模块化

```
┌─────────────────────────────────────────────────────────┐
│ Layer 3  App / Game           游戏代码、编辑器、工具       │  ← 用户只碰这层
├─────────────────────────────────────────────────────────┤
│ Layer 2  Runtime Modules      render / platform / input  │
│           (可插拔组件)         audio / physics / ui / ecs │  ← "组件"
├─────────────────────────────────────────────────────────┤
│ Layer 1  Engine Core          模块系统、服务注册表、事件总线│
│           公共运行底座         filesystem、jobs、logging   │
│                               asset registry、math types │
├─────────────────────────────────────────────────────────┤
│ Layer 0  Infra                容器/内存/字符串/反射/serde  │  ← 只依赖标准库
│           纯工具库             tracer/GId/Tag/Optional    │
└─────────────────────────────────────────────────────────┘
```

三条铁律:

1. **依赖只能向下**:Layer 2 只依赖 Layer 1/0;Layer 1 只依赖 Layer 0;
   Layer 0 只依赖标准库。任何环在 configure 阶段报错。
2. **同层之间不互相 include**:render 需要窗口事件?不许 include platform,
   只许订阅事件总线(§5、§7)。
3. **实现永远藏在 private**:跨模块可见的只有 public 头。

三类契约(模块间沟通的全部形式):

| 契约 | 层级 | 载体 |
|---|---|---|
| 接口文件契约 | 编译期 | public 头文件(§6.1) |
| 构建契约 | 链接期 | CMake target 依赖图(DAG) |
| 数据文件契约 | 运行期 | 资产/配置文件的容器协议(§6.2) |

参考系:模块目录结构借鉴 UE(BUILD.cs 式每模块自描述);资源句柄借鉴
Godot(RenderingServer + RID);事件借鉴 UE 多播委托 + Godot signal/call_deferred。
**静态链接,不做动态 DLL 装载**(见 §8 否决清单)。

---

## 3 公共部分的组织

### 3.1 infra 层(已有,保持三不)

- **不含引擎概念**:数学类型(矩阵/四元数)、资源句柄、实体、窗口等一律不进 infra。
  infra 是"可独立开源、可复用"的纯工具库。
- **不依赖引擎**:永远只依赖标准库(这是 `InfraTests` 可独立构建测试的前提)。
- **不向上 include**:反向 include 由守卫脚本抓。

### 3.2 core 层(新增,引擎运行底座)

公共部分不是一个大 Core,而是两层、各自细粒度:

```
src/core/
  module/      # 模块清单、注册、启动拓扑排序
  service/     # 服务注册表(键=接口类型,值=实现指针)
  event/       # 事件总线(§7)
  filesystem/  # 引擎级文件抽象(VFS/打包)
  asset/       # 资产类型注册表 + 文件容器协议(§6.2)
  math/        # 引擎数学类型
  jobs/        # 任务系统(可选)
```

### 3.3 命名空间与 include 根

- 全引擎根命名空间统一为 `pictor`(现有 infra 的 `infra` 命名空间并入
  `pictor::infra` 或文档化豁免,建议前者,一次性重命名成本很低)。
- include 路径强制带模块前缀:`<pictor/render/Renderer.h>`、
  `<pictor/core/event/EventBus.h>`。跨模块只允许这种形式;
  相对路径 include(`"../platform/..."`)由守卫脚本判死刑。
- 保留 `Infra` umbrella target 作为"我全都要"便捷入口,但**引擎内部代码
  一律链接细粒度 target**(`Pictor::InfraContainers` 而非 `Infra`)。
  这是"只引入需要的部分"在构建系统里的落地。

---

## 4 模块解剖与注册

每个组件统一为:

```
src/runtime/render/
  public/pictor/render/     ← 唯一对外面:纯接口、纯数据类型、句柄
    Renderer.h              #   只 include <pictor/...> 与标准库
    RendererTypes.h         #   句柄、枚举、纯 POD 数据
  private/                  ← 实现 + 内部头,外部永远看不到
  CMakeLists.txt            ← 定义 Pictor::Render target
  module.json               ← 模块清单
```

规则:

1. **public 头三禁**:禁止第三方类型(SDL/Vulkan/glm)、禁止实现类字段、
   禁止 include private 头。做不到就 pimpl 或换句柄。
2. **依赖即声明**:`target_link_libraries(Pictor::Render PUBLIC Pictor::CoreMath
   PRIVATE Pictor::InfraContainers)`。PUBLIC = 我的头里用到,PRIVATE = 只有
   .cpp 用到。依赖图即文档。
3. **module.json 清单**(文件协议的一部分,同时喂给 CMake 与运行时):

```json
{
  "name": "Pictor.Render",
  "apiVersion": 1,
  "dependencies": ["Pictor.Core", "Pictor.Infra"],
  "provides": ["IRenderService", "RenderAssetLoader"],
  "emits": ["ResizeEvent", "DeviceLostEvent"],
  "assetTypes": ["mesh", "material", "shader"]
}
```

4. **可选依赖 = 不依赖**:不装 UI 模块,整个二进制就不存在 UI 代码。
   手段是 §5 的 B/C 机制:代码只依赖接口头与事件类型,运行期查不到服务就
   优雅降级(返回 nullptr、走 fallback),而不是链接失败或崩溃。

---

## 5 模块间通信(内存内)

### 5.1 五种机制选型

| 机制 | 何时用 | 耦合度 | 例子 |
|---|---|---|---|
| A. 显式接口注入 | 强依赖、生命周期清晰 | 低 | `Renderer(IPlatformWindow&, IAllocator&)` |
| B. 服务注册表 | 可选依赖、跨层查询 | 极低 | `getService<IAudioService>()` 可能为空 |
| C. 事件总线 | 通知类、一对多、解耦横向依赖 | 极低 | Resize → render/ui/physics 各自订阅 |
| D. 句柄(GId/RID) | 跨模块引用资源 | 极低 | UI 持 MeshRid,不碰渲染器实现 |
| E. ECS 数据平面 | gameplay 内部通信 | 无 | 组件数据 + 系统,零直接调用 |

- A 是默认,B/C 是逃生舱:依赖能写进构造函数的,不许去注册表偷。
- 事件总线(机制 C)是唯一的"订阅形"通道,完整设计见 §7。

### 5.2 渲染器与数据模块:依赖反转 + 提交模型

**核心结论:关卡、UI、粒子都是独立模块,渲染器也是独立模块,渲染器不依赖
它们中的任何一个。**

- 数据流:关卡/UI/粒子 → 渲染器(数据从数据模块流向渲染器);
- 依赖方向:关卡/UI/粒子模块 → 渲染器公共接口(与数据流相反)。

渲染器的公共面只由"渲染器类型"构成:`RenderMeshHandle` / `RenderMaterialHandle` /
`RenderTextureHandle`(资产句柄,网格/材质/着色器/纹理是渲染器拥有的资产,经
§6.2 的资产注册表加载)、`RenderItem`(变换/包围盒/网格/材质/排序键/可见性)、
`LightProxy`、`Camera`、`CanvasItem`(2D 图元:顶点/图集/裁剪/z 排序键)、
`InstanceBufferHandle`(实例化)、`RenderWorld::add/update/remove`(增量修改)。

渲染器对外依赖只有:core、RHI、平台窗口接口、资产注册表。
**没有 scene,没有 ui,没有 particles。**

各数据模块是"翻译者":

| 渲染器看到的东西 | 权威数据在谁手里 | 推给渲染器的形态 | 渲染器是否知道原始概念 |
|---|---|---|---|
| 关卡几何、变换、灯光 | scene 模块(实体、层级、场景图) | RenderItem / LightProxy 增量更新 | 不知道"关卡/实体" |
| UI 内容 | ui 模块(控件树、布局、命中测试) | 按绘制顺序排好 z 的 CanvasItem 批次 | 不知道"控件/树" |
| 粒子 | particles 模块(发射器状态、模拟) | 每帧写实例缓冲 + 一条 instanced item | 不知道"发射器" |
| 网格/材质/着色器/纹理 | renderer 自己的资产系统 | 资产句柄(自产自销) | — |

五个关键决策:

1. **增量推送,渲染器持有 render-side copy**:渲染器内部维护场景副本;scene 每帧
   只推变化。渲染器需要的"组织好的结构化数据"由渲染器用渲染项**自建**
   (BVH、draw list、GPU 缓冲),关卡的结构(实体层级)永不越界。
2. **剔除放哪**:scene 维护正确 bounds,渲染器做视锥/遮挡剔除(将来 GPU-driven
   也顺理成章,因为渲染器只读自己 GPU 侧副本)。
3. **UI 特殊但不破例**:UI 自己负责布局与 z 排序,提交带排序键的 CanvasItem
   批次;渲染器只看到"2D 图元流"。
4. **粒子走实例缓冲**:模拟归 particles,绘制归 renderer。
5. **与其余设计衔接**:渲染器内部异常(device lost、resize)经事件总线广播,
   数据模块订阅后重建自己的渲染项(依赖方向依然不反转);资产走注册表 + 文件协议。

帧流程(引擎框架编排,模块各干各的):

```
update:   scene.update → ui.update → particles.update    (改各自权威数据)
submit:   renderer.beginFrame                             (渲染器开始收)
          scene.submit → ui.submit → particles.submit     (各自翻译并推送)
render:   renderer.render   ← 内部:剔除、排序、合并、GPU 提交
present:  renderer.present
```

---

## 6 文件通信协议

### 6.1 接口头文件契约(编译期,模块↔模块)

模块之间对话的唯一合法媒介是对方 public 头。协议规则:

1. **一概念一头**:每个 public 头只表达一个稳定概念。
2. **版本显式化**:`#define PICTOR_RENDER_API_VERSION 1` + 实现提供
   `getApiVersion()`;加载前校验,不匹配拒绝合作(为将来插件/热更留口)。
3. **ABI 稳定性分层**:`stable`(虚表/句柄/POD,永不改布局)/ `evolving`
   (可加不可删改)/ `internal`(private 区,任意改)。
4. **禁止类型传染**:公共协议里不出现 STL 容器(除 std::string)、第三方类型、
   实现类。协议是外交辞令,内部随便乱。
5. **守卫自动化**:CI 跑两条检查——public 头 include 白名单、跨层反向 include。

### 6.2 数据文件协议(运行期,模块↔文件↔模块)

已有 serde 反射链(对象 → Reflect → SerdeADT → SerdeEngine → 文件),缺的是
**容器与版本协议**,分四层:

```
┌─ Layer 4: 容器层 ────────────────────────────────────────┐
│  magic "PCTR" + 格式版本(主.次) + 端序标记 + 校验和        │
│  + TOC: [ {typeId, name, offset, size, schemaVer}... ]   │
├─ Layer 3: 类型注册表(Asset Registry)──────────────────────┤
│  typeId(四字码或 GId) → 所属模块 → schema → loader         │
│  每个模块启动时注册自己的类型:"mesh" 归 render 管…          │
├─ Layer 2: 字段编码(基于 Reflect + SerdeADT,字段带稳定 ID)  │
├─ Layer 1: 字节编码(SerdeEngine:Binary 为主,               │
│             JSON/TOML/INI 为调试/手工编辑形态)              │
└──────────────────────────────────────────────────────────┘
```

核心条款:

1. **一个文件 = 一个 TOC + 若干类型化 chunk**。读取时各模块只认自己的 chunk,
   不认识的跳过并告警——"模块通过文件通信却互不认识":文件是共享契约,
   注册表是翻译官。
2. **版本三段式**:容器版本 + 每 chunk 独立 `schemaVer` + **加法演化原则**
   (新版本只加字段、旧字段只弃不删、读者跳过不认识的字段)。
   向前兼容与向后宽容都靠这一条。
3. **跨对象引用永远用 GId,不用指针/索引**:场景文件里 `{ "ref": "<GId>" }`;
   加载分两趟(建对象登记映射 → 解析引用);悬挂引用给缺省对象 + 告警。
4. **文本与二进制是同一协议的两个编码**:人工编辑/审阅用 JSON/TOML 形态,
   发布/热路径用二进制形态。
5. **迁移器注册制**:类型注册表里除 loader 外注册 `migrator(v, v+1)`,
   读旧版本链式升级,写出永远最新。数据迁移是协议的一部分,不是事后补丁。
6. **传输无关**:同一容器协议可用于磁盘文件、内存缓冲、将来编辑器↔运行时的
   socket/pipe——今天做文件,将来不需要重做。

模块要对外通信只需一件事:在资产注册表登记自己拥有的类型。
加一个音频模块 = 加一个目录 + 注册 `"soundbank"` 类型 + 订阅事件,
不动任何现有代码。

---

## 7 事件订阅系统(最终设计)

### 7.1 心智模型

> **游戏引擎的事件系统是一个"受限线程内的调用列表"(confined call-list),
> 不是消息中间件。** 线程安全靠数据禁锢实现;跨线程通信只有一个队列原语;
> 顺序由帧结构 + flush 点决定,不由调度器决定。

### 7.2 核心结构

```
┌──────────────────── EventBus(单类,运行时创建) ────────────────────┐
│ 创建: EventBus::create("gameplay") → 捕获 thisThreadId()           │
│ 线程契约: 所有入口 Debug 断言"当前线程==创建线程";                  │
│           Release 零检查、零原子、零锁(文档化契约)                  │
│                                                                   │
│ 订阅表: 每事件类型一条静态订阅链表(编译期直连,无哈希查找)            │
│         ObjectPool<SubNode> {next, gen, fn, userdata, tombstone}  │
│         SubscriptionHandle {index, gen} RAII,幂等退订              │
│                                                                   │
│ emit<E>(...)          立即:同步调用订阅者(const ref,仅回调内有效)   │
│ emitDeferred<E>(...)  延迟:写入定长 SPSC 环(FIFO+水位线防重入)      │
│ flush()               释放点:排空 inbox → 派发延迟环 → 盖 seq →     │
│                       清扫墓碑                                     │
│ pushInbox<E>(...)     任意线程调用:MPMC 入站队列(唯一线程安全组件)  │
└───────────────────────────────────────────────────────────────────┘
```

### 7.3 线程契约:运行时绑定线程 id(否决编译期模板后的修正)

- **一个 EventBus 类,不模板化总线模式**。`create()` 时在运行时捕获创建线程 id:
  gameplay framework 启动时在自己线程上创建一条总线,它就是"单线程内部总线";
  任何模块任何线程随时可创建自己的总线,互不相干。
- Debug 构建:subscribe/emit/flush 入口断言线程一致(一次 thread_local 读取);
  **Release 构建:零检查**,违反即未定义行为——这是文档化契约,不是运行时检查。
- 这是行业标准做法:UE `check(IsInGameThread())`、Godot 主线程断言,
  全部是"契约 + 断言",没有一个是靠类型表达的。
- 隔离性双闸门:总线实例由 gameplay framework 私有持有(外部拿不到实例);
  即使拿到了,不在创建线程上也过不了 Debug 断言。
- 跨线程投递不进入事件模式,而是走 inbox(§7.5):**线程安全被压缩进一个
  队列原语,而不是渗透整个事件系统**(Godot `call_deferred` 模式)。

### 7.4 订阅表:静态链表、令牌、墓碑

- **每事件类型一条静态订阅链表**:`subscribe<E>` 直接拿到 E 的链表头,
  emit 时**零查找**(UE 多播委托做法)。哈希表只留给将来脚本动态事件(Phase 4)。
- 订阅节点来自 ObjectPool(槽位稳定 + O(1) 擦除是令牌机制的前提)。
- **令牌** `{节点下标, generation}` 打包 64 位防 ABA;`SubscriptionHandle` RAII,
  析构自动退订、幂等。
- **退订 = 打墓碑**:派发中不许改结构,遍历时退订只置 tombstone,
  `flush()` 结束时统一清扫归还槽位。派发路径因此零锁。
- 扇出顺序 = **订阅顺序**(先订阅先收到),不设数值优先级。
- 回调形态:订阅时把可调用对象一次性擦除成 `fn 指针 + userdata`
  (thunk 分配发生在冷路径);派发路径永远只做一次间接调用。
  **禁止 std::function 出现在热路径**。
- 作用域订阅:`subscribeScoped<E>(owner, cb)`——组件 attach 时订阅,
  析构自动清理,消灭"忘退订 → 悬垂回调"。

### 7.5 派发语义:两种模式 + 一个释放点 + 一个入站队列

| API | 语义 | 线程 |
|---|---|---|
| `emit<E>(args...)` | 立即同步调用订阅者(函数调用语义,调试器友好) | 创建线程 |
| `emitDeferred<E>(args...)` | 压入定长 SPSC 环,不调用任何人 | 创建线程 |
| `flush()` | 唯一释放点:排空 inbox → 派发延迟环(盖 seq)→ 清扫墓碑 | 创建线程 |
| `pushInbox<E>(...)` | 跨线程投递(唯一线程安全入口,MPMC) | **任意线程** |

- **延迟推送(需求)**:生产者只 `emitDeferred`,完全不感知何时、按什么顺序派发;
  引擎主循环在选定的帧时刻调用 `flush()`。**flush 点 = 一帧内事件的确定性边界**。
- gameplay 推荐全走 deferred:天然防重入、天然有序、可批量。
- **水位线防重入**:flush 开始时对延迟环记录队尾水位线,只派发水位线之前的事件;
  flush 过程中新 emitDeferred 的事件排到水位线之后 → 下一轮 flush 放出。
  同帧事件永不嵌套(无栈溢出、无"顺序取决于嵌套深度"的非确定性)。
- **显式 API,不自动选择**:emit 就是同步、pushInbox 就是跨线程,没有
  "比较线程 id 自动走快慢路径"的隐式魔法(见 §8 否决清单)。
- **顺序模型(否决优先级后)**:谁先谁后由结构表达——输入先于逻辑 →
  输入总线先 flush;逻辑先于渲染 → flush 点放在渲染提交之前;
  同总线同 flush 点内 = FIFO。顺序是架构图上的位置,不是数值比较。
- **seq 盖章**:flush 排空时给每条事件盖递增 seq(调试/断言/将来录制回放用),
  成本一次 u64 写。
- **风暴保险丝 = 有界环本身**:环满时 Debug 断言,Release 丢弃新事件 + 原子计数 +
  一次性日志。不需要四档丢弃策略、不需要每帧派发预算(见 §8)。

### 7.6 所有权规则:值语义一条

- **唯一规则**:`emit<E>(args...)` 原地构造(或 move),事件包持有值;
  订阅者回调拿到 `const E&`,**仅在回调内有效,需要留存就拷贝**。
- 需要"共享大对象"?事件字段放引用计数句柄(现有内存模块的概念),
  共享所有权由句柄承担,**总线看到的仍然是一个值**。
- 被否决的模式(见 §8):借用(替代:直接函数调用)、独占(替代:move 进句柄再发)。
- 事件仍是数据不是对象图:禁止裸指针字段与 STL 容器字段,用 GId/句柄/interned id;
  ≤96 B 内联于包,超大/超对齐走按类型 ObjectPool;nothrow-move 静态断言。

### 7.7 API 草图

```cpp
EventBus bus = EventBus::create("gameplay");       // 运行时绑定创建线程

auto h = bus.subscribe<EPlayerDied>(onPlayerDied); // 先订阅先收到
h.reset();                                          // 幂等退订 / 析构自动退订

bus.emit<EPlayerDied>(playerId, killerId);          // 立即:像函数调用
bus.emitDeferred<EPlayerDied>(playerId, killerId);  // 延迟:flush 时放出
bus.flush();                                        // 帧内固定点统一放出,返回派发数

bus.pushInbox<EAssetLoaded>(handle);                // 任意线程调用(唯一线程安全入口)
```

配套静态断言:`IsEvent<E>`(POD/nothrow-move 检查)、`sizeof(E) ≤ 96` 提示走池、
未注册反射的事件 Debug 告警(将来录制回放会漏掉它)。

### 7.8 性能合同

| 路径 | 目标 |
|---|---|
| `emit` 单订阅者 | ~5–15 ns(静态链表直连,接近一次虚调用) |
| `emitDeferred` 入队 | ~10 ns(SPSC 环,零原子) |
| `flush` 扇出 | 每订阅者 ~2–5 ns(fn 指针连续迭代) |
| `pushInbox` 跨线程 | ~50–100 ns(一次 MPMC 原子入队) |
| 稳态分配 | 0(10 万事件后 malloc 计数断言) |
| 内存 | 初始化定容,运行期零增长 |
| 派发中退订 | 无崩溃、无泄漏、结果与预期一致 |

基准(用现有 tracer/Bm 框架)必测:单事件扇出 1/16/256 订阅者、4 线程 × 1M 事件
inbox 入队、10 万事件零分配、派发中退订 1000 次、风暴(环满)丢弃计数正确。
纳秒目标是软指标,以 profiling 实际数据为准;零分配是硬指标。

### 7.9 与现有 infra 的映射

| 现有件 | 角色 |
|---|---|
| [MPMCQueue.hpp](../src/infra/containers/MPMCQueue.hpp) | inbox(唯一线程安全组件);`tryPopBulk` 批量排空 |
| [ObjectPool.hpp](../src/infra/containers/ObjectPool.hpp) | 订阅节点池、超大事件池 |
| [Reflect.hpp](../src/infra/reflect/Reflect.hpp) + [SerdeServer.hpp](../src/infra/serde/SerdeServer.hpp) | 将来录制/回放:事件 ⇄ SerdeADT ⇄ 文件 |
| [GId.hpp](../src/infra/functions/GId.hpp) | 事件字段里的稳定引用 |
| [FlatHashTable.hpp](../src/infra/containers/FlatHashTable.hpp) | **不在热路径**;留给 Phase 4 脚本动态事件 |
| [Any.hpp](../src/infra/containers/Any.hpp) | 同上,动态事件通道 |
| [Tag.hpp](../src/infra/functions/Tag.hpp) | 总线命名/分组(可选) |
| tracer/Bm | 基准与回归 |

### 7.10 硬件输入事件:完全支持,但有一条职责边界

鼠标/键盘/手柄/触摸正是事件系统的典型用例,核心设计**零改动**;只有一处小的、
有具名用例的扩展(`consumed` 标志)。

输入事件的三个特点与对应适配:

1. **高频率、突发性**(鼠标移动每秒上千条)——唯一的陷阱。专业做法是把输入拆成
   两条通道:
   - **连续量 → 设备状态快照(轮询,不进总线)**:input 模块维护每帧双缓冲的
     设备状态(鼠标位移、按键 held、摇杆值、触摸点),gameplay 每帧直接采样。
     把 mouse move 逐条塞进回调扇出既浪费(上千次 × 扇出成本)又语义错误
     (一帧内只关心累计位移,不关心 OS 报了多少条)。
   - **边缘事件 → 总线**:KeyDown/KeyUp、MouseButtonDown/Up、TextInput、
     TouchBegin/Move/End、GamepadConnected/Disconnected。这些是"发生了什么",
     必须一条不丢地送达。
2. **顺序即结构**:输入事件进**专用 input 总线**,帧首第一个 flush(§7.5 顺序模型
   已预留:"输入先于逻辑 → 输入总线先 flush")。
3. **路由与消费(UI 优先)**:点击被 UI 命中后不得再触发游戏逻辑。唯一新增机制:
   输入事件结构带 `consumed` 标志;对声明"可中断"的事件类型,扇出按订阅顺序进行,
   **任一订阅者置位即停止后续扇出**。UI 在应用装配时先订阅(订阅顺序本就是结构
   顺序,不引入优先级),命中的控件置位;gameplay 后订阅,检查标志或收不到。
   焦点管理、控件级命中路由属于 input/UI 模块自己的职责,**不进总线**。

线程适配:SDL 轮询在主线程 → `emitDeferred` 进 input 总线;将来平台模块迁到独立
窗口线程 → 改走 `pushInbox`,**总线本身零改动**——这正是 inbox 存在的意义。

事件结构(全部 POD,≤96 B 内联,遵守 §7.6 事件即数据):

```
KeyDown          {DeviceId, KeyCode, ScanCode, Mods, RepeatCount}
TextInput        {DeviceId, utf8[32]}          ← 固定内联缓冲,不用 std::string
TouchBegin       {FingerId, X, Y, Pressure, DeviceId}
GamepadConnected {DeviceId, PlayerSlot}
```

管线与帧流程:

```
OS/SDL ──▶ platform 模块 ──▶ input 模块 ──┬─ 设备状态快照(轮询,gameplay 采样)
                                          └─ 边缘事件 → input 总线(帧首 flush)
                                               │
                                               ├─ UI 先订阅:命中 → 置 consumed
                                               └─ gameplay 后订阅:检查 consumed
```

明确不做:mouse move 逐事件回调(走状态快照)、总线内做事件合并(input 模块只发
边缘事件,天然已实现)、总线内做焦点/控件路由(属 UI 模块)。

---

## 8 设计演进:被否决的方案与原因

| 否决项 | 曾提出于 | 否决理由 |
|---|---|---|
| 编译期总线模板 `EventBus<EBusMode>` | 事件 v2 | 模板传染全部消费者;单线程假设的本质是"契约+断言"不是类型;编译期区分换来的性能≈0 |
| 快慢路径自动选择(emit 时比线程 id) | 事件 v2 | 隐式魔法;专业做法是显式 API(`emit` / `pushInbox`) |
| N 级事件优先级队列(MLFQ)+ 老化晋升 | 事件 v2 | OS 调度优先级源于 CPU 竞争+抢占,游戏事件两者皆无;顺序应由 flush 点/总线结构表达;饿死问题不存在,老化解决不存在的问题 |
| 订阅者数值优先级 | 事件 v1 | 标准解法是订阅顺序;输入预处理用"输入总线先 flush"结构性解决 |
| 四种所有权模式(值/借用/共享/独占) | 事件 v2 | 只有值语义是行业标准(UE/Godot);共享=句柄字段,借用=直接函数调用,独占=move 进句柄 |
| 四档风暴丢弃策略 + 每帧派发预算 | 事件 v1 | 有界环本身就是保险丝;Debug 断言 + Release 丢新计数足够 |
| FlatHashTable 在热路径查订阅表 | 事件 v1 | 每事件类型静态链表直连,零查找(UE 多播委托做法) |
| 动态 DLL 模块装载/热重载 | 架构 | 先练静态链接下的契约纪律;版本宏已留口,届时再加 |
| IDL 代码生成 | 架构 | Reflect 已够用,等接口多到手工维护成本显性化再说 |
| 模块间 RPC/跨进程 | 架构 | 文件协议做传输无关设计即可,不真做 IPC |
| 大而全 `Engine.h` 一键包含 | 架构 | 一出现,组件化名存实亡 |

**加回触发条件**(必须出现具名用例才动手,写进设计文档):

| 被砍项 | 加回条件 |
|---|---|
| 高/低两档事件优先级 | 同一 flush 点内两类事件必须有序,且拆两个总线/两个 flush 点不自然 |
| 共享所有权模式 | 有事件负载大到拷贝成本不可接受(先试句柄字段) |
| 动态事件(Any/字符串注册) | 脚本语言接入(Lua/C# 那天) |
| 录制回放 | 需要网络同步或确定性回归时;flush 点即录制边界,seq 已备好 |
| 异步监听者(每订阅者 MPSC) | 有模块确实要在自己线程解耦消费(音频/日志落盘) |

---

## 9 落地路线图

按序执行,每步可独立提交:

1. **统一命名空间 + include 根**(半天):`infra` → `pictor::infra`(或文档化豁免);
   全引擎 include 前缀化;守卫脚本进 CI。
2. **拆 Renderer 的窗口职责**:窗口创建/SDL 事件移入 platform 模块(补全
   [IGenericPlatform.h](../src/runtime/platform/IGenericPlatform.h)),render 改为
   接收 `IPlatformWindow` 接口;`SDL_Window*` 从
   [Renderer.h](../src/runtime/renderer/Renderer.h) 公共面消失。
   这一步验证 §5.1 的机制 A。
3. **建 src/core 三件套**:服务注册表、事件总线(§7 Phase 1)、module.json 机制。
   把 resize 事件流改造成走总线。
4. **CMake 细粒度化**:infra 子库 target 统一 `Pictor::Infra*`、runtime 统一
   `Pictor::*`;根 [CMakeLists.txt](../CMakeLists.txt) 加"依赖图必须是 DAG"检查
   (遍历 target,环即 fatal error)。
5. **实现容器协议**:在 [SerdeServer.hpp](../src/infra/serde/SerdeServer.hpp) 之上
   加 TOC/版本/chunk 层 + 资产类型注册表 + 两趟 GId 解析 + 迁移器。
   用"材质文件含多 chunk"当验收用例。
6. **接第二个组件(UI 或 audio)**:以"第三方视角"验收整个架构——只允许它 include
   `<pictor/...>` 公共头、只注册自己的资产类型、经事件与服务协作。
   做完这一个,架构才算被证明。

事件系统自身分阶段(与上述并行,可先于 5/6):

- **Phase 1**:一个 EventBus 类 + 运行时线程绑定 + 静态订阅链表 + 令牌/墓碑 +
  `emit`/`emitDeferred`/`flush` + 有界环 + 水位线。约 2–3 个头文件,立刻可用。
- **Phase 2**:MPMC inbox + `pushInbox` + 丢新计数。
- **之后**:严格按 §8 触发条件逐个评估,不做计划外建设。

---

## 10 反模式清单(评审规则)

- ❌ 渲染器 include scene/entity 头、遍历实体树、判断"是不是 UI 控件";
- ❌ 渲染器每帧从 game 侧拉取整个场景重读(应增量推);
- ❌ 把渲染器内部对象指针暴露给数据模块当普通指针用(只给句柄);
- ❌ 热路径字符串事件名/比较、std::function、mutex、动态分配;
- ❌ 事件回调里留存 `const E&` 引用越过回调边界(包会被复用);
- ❌ 依赖跨线程事件的全序(只有 flush 点粒度的顺序保证);
- ❌ 用事件替代模块内部普通函数调用(事件只跨模块/跨线程);
- ❌ 全局单例总线包打天下(按模块分区,UI 风暴不得阻塞 world);
- ❌ 优先级数字表达顺序(顺序用 flush 点/总线结构表达);
- ❌ 未经具名用例的"万能机制"(见 §1 纪律 4)。
