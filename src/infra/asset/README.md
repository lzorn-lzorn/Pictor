# infra/asset — 资产系统模块设计文档

全引擎统一的资产容器、导入管线与运行时生命周期。所有源格式（OBJ/MTL/
PNG/CSV/XLSX/glTF/WAV/TTF…）经"翻译 → 烹饪 → 打包"收敛为同一种
二进制产物格式 **`.asset`**，进内容寻址缓存、增量数据库与运行时注册表；
运行时提供句柄化的同步/异步加载、创建/查询/变更/删除/持久化 API。

---

## 1. 分层架构

```
┌───────────────────────────────────────────────────────────────────────┐
│ 信封层   Asset(PAS2 二进制信封) / AssetType / DependencyRole           │
│ 运行时   AssetManager(句柄注册表+Provider, 同步/异步) / AssetCodec     │
│ 编排     ImportService(限额→哈希→翻译→管线→多产物→缓存→数据库)         │
│ 翻译     ITranslator(格式知识唯一栖身地: obj/mtl/pas/gltf/wav/csv/xlsx)│
│ 策略     Pipeline/IPipelineStep(校验/发射附加产物, 确定性, 哈希入键)   │
│ IR+持久  MeshData/SceneData/MtlData + 各域 IR + AssetCache/AssetDatabase│
└───────────────────────────────────────────────────────────────────────┘
```

依赖方向严格单向：**infra/asset 不感知任何业务类型**；纹理/UI/数据表/
骨骼等能力全部经显式注册注入（codec 注册表 + 翻译器注册表 + 管线步骤），
引擎侧在 engine/asset/AssetModule.cpp 统一装配。

## 2. 核心概念

| 概念 | 类型 | 语义 |
|---|---|---|
| **Url** | `infra::Url` | 来源定位符（进程内注册表键；`hash()` 为索引键） |
| **GId** | `infra::GId` | 持久随机身份（跨会话引用、序列化；全零=未分配） |
| **ContentId** | `ContentId` | 负载的 BLAKE3-256 内容指纹（内容寻址/完整性/去重） |
| **AssetHandle** | `AssetHandle` | 运行时槽位句柄（世代计数，删除即失效） |
| **依赖边** | `AssetDependency` | `{Role, Url, ContentHash}` —— 类型化角色（材质槽/贴图绑定/图集区域/LOD/外键…） |

## 3. `.asset` 二进制格式（PAS2，小端）

```
+0  u32 Magic 'PAS2'(0x32534150)   +4 u16 Version=1   +6 u16 Flags(保留)
+8  u32 Type(EAssetType)           +12 u32 HeaderCrc(crc32, 自身清零参与)
+16 u64 PayloadSize                +24 u64 RawSize(v1 相等)
+32 u8×32 ContentId(BLAKE3-256)    +64 GId(16B)
+80 u32 DepCount                   +84 u32 SectionCount(v1=1)
+88 u64 SectionTableOffset
依赖表: DepCount × { u16 Role, u16 UrlLen, Url字节, u64 ContentHash }
节表  : SectionCount × 32B { u32 KindId, u64 Offset, u64 Size, u64 RawSize, u8 Flags }
节体  : 主负载节 KindId = 0xFFFF0001(MainPayload)
```

- **确定性**：声明序=字节序，无时间戳；同负载恒同字节（含 BLAKE3 身份）；
- **防御**：所有读取逐字节界内校验，未知版本/标志/节类别显式拒绝；
- **单资产与发布包**：单资产落 `.asset` 文件；发布打包经 `asset/pkg`
  聚合为 `.pkg`（条目=完整 PAS2 信封，排序索引+二分）。

### 状态机

```
Empty --finishLoad--> Loaded --as<T>()解码--> Ready
  │(markLoading)                              │
  ▼                                           ▼
Loading(异步在途) ←────────────── 失败 → Failed(记录原因, 可重试)
```

值语义（`shared_ptr<Impl>` 拷贝 O(1)）；`Ready` 后任意线程并发读。

## 4. 运行时 API（AssetManager）

| 分组 | API |
|---|---|
| 加载 | `loadSync(Url)` / `loadUser(.asset 路径)` |
| 异步加载 | `requestAsync(Url, Priority)`(句柄先发, 状态 Loading) / `loadAsync`(Future 式可 co_await + 回调式) / `cancelAsync` / `doPollAsync`(所有者线程完成泵) / `pendingAsyncCount` |
| 查询 | `find(Url/GId)`、`asset(Handle)`、`isAlive`、`doForEachAlive`、`findDependents` |
| 创建 | `create<T>(Url, Type, 原生对象)`（codec 编码，不经导入管线）、`createFromBytes`、`registerOrGet`、`createOrReplace`、`duplicate` |
| 变更 | `rename`、`reload`、`mutate<T>(Fn)`（解码→修改→重编码→重算 ContentId） |
| 卸载 | `unloadPayload`（回 Empty，身份保留）、`unloadDecoded`（回 Loaded） |
| 删除 | `evict`（出注册表，句柄失效）、`destroy(Url, Policy)`：`FailIfReferenced`/`Cascade`/`Force` |
| 持久化 | `save(Handle, 路径)`（原子写 .asset）；用户内容与构建清单分域 |

### 异步加载契约

- **句柄先发**：`requestAsync` 立即返回句柄（状态 `Loading`），字节由
  `infra::WorkerPool` 读入；池未初始化时降级为内联同步读；
- **完成泵**：`doPollAsync` 在所有者线程执行状态迁移（finishLoad）、
  回调触发与 Future 解析 —— 单所有者契约不变，worker 只负责"拿字节"；
- **三种消费**：Future 式（`co_await` 得 `expected<AssetHandle, TaskError>`）、
  回调式、状态轮询式（`asset(Handle)->state()`）；
- **合并与取消**：同 Url 在途请求合并同一句柄、回调多投递；`cancelAsync`
  后完成时落 `Failed`（错误码 `Cancelled`）；`loadSync` 与在途异步同 Url
  混用时返回 `InvalidState` 显式拒绝。

**值语义诚实约定**：删除=注册表级注销；外部持有的 `Asset` 值按
shared_ptr 自然存活，误用由句柄世代失效显式暴露。

字节源经 `IAssetProvider` 分派（File/Http/Pak）；Provider 可经
`typeHintFor` 提供类别提示（发布包内 URL 扩展名无类别语义时由信封头恢复）。

## 5. 导入管线（ImportService）

```
源字节 → 限额+FNV哈希 → 翻译器探测(扩展名+头字节)
  → [增量命中: 数据库记录(源哈希/设置哈希/翻译器版本一致) → 缓存读 .asset, 跳过翻译]
  → 翻译(ITranslator, 产出格式无关 Asset)
  → 管线(按类别; 步骤可经 PipelineContext::Products 发射附加产物)
  → 全部产物: pack → 缓存写(内容寻址, 原子) → 数据库记录 → 数据库落盘
```

- **缓存键** `CacheKey = FNV-1a64(源哈希 ‖ 翻译器id ‖ 翻译器版本 ‖
  设置哈希 ‖ 管线哈希 ‖ 产物序号)` —— 任一输入变化即换键；
- **多产物**：主产物 + 步骤发射的附加产物各自独立缓存/入库；缓存命中
  路径只恢复主产物（v1）；
- **数据库语义**：`put` 按"同 Id 或同 (来源,缓存键)"覆盖；提交段自动
  `save()` 落盘（原子写），消费方启动时 `load()` —— 增量缓存跨进程生效；
- **错误模型**：`std::expected<T, ImportError>`（阶段+错误码+消息）。

## 6. 类型化设置（TypedSettings）

各域预设结构经 serde 挂载进 `ImportSettings::Extra`（键+值），按 Key
规范排序进入 `contentHash()` —— 换预设即换缓存键：

```cpp
infra::asset::setTypedSetting(Settings, "mesh", MeshCookSettings{...});
auto Mesh = infra::asset::getTypedSetting<MeshCookSettings>(Settings, "mesh");
```

## 7. 资产类别与子模块

| EAssetType | 子模块 | 负载/说明 |
|---|---|---|
| Mesh/Scene/MaterialLibrary | 内置 codec | PMS1/PSC1/PMT1 二进制 IR |
| Texture/TextureContainer | `asset/texture` | 源图 RGBA8 / KTX1·KTX2·DDS（含 basis 转码与 UASTC DFD-model 识别） |
| DataTable(16) | `asset/datatable` | CSV/Excel 统一翻译 → 列式 TableWorkbook（主键哈希索引、外键 Role 边） |
| Skeleton(18)/Animation(19) | `asset/skeleton` | 骨架/蒙皮/剪辑 IR + glTF 翻译 + 重定向/根运动/量化压缩 |
| Audio(12) | `asset/audiocook` | WAV 解析/codec（Opus 等编码后端留扩展点） |
| Font(11) | `asset/fontcook` | FreeType 字形光栅化/图集/SDF |
| Video(17) | 类型保留 | 平台解码旁路（未接翻译器） |
| — | `asset/cooktexture` | mip 链/sRGB/尺寸规范化/图集打包/GPU 压缩（UASTC·ETC1S→KTX2） |
| — | `asset/cookmesh` | 焊接/法线/切线/QEM-LOD/凸包碰撞 |
| — | `asset/pkg` | `.pkg` 运行时包构建/读取/PakProvider |

独立模块均以 `Infra*` 静态库提供，不进 Infra 伞形目标，按需链接；
第三方依赖全部 PRIVATE（平台头不出公共头）。

## 8. 序列化（infra/serde 二进制引擎）

- `SerdeBinaryEngine`：SerdeADT ↔ 字节（小端、zigzag 变长、长度前缀、
  全量界内校验、嵌套深度上限、确定性）；
- `serde::binary_block`：`vector<POD>` 整块进出（内存布局=文件布局，
  与 GPU 上传一致），逐元素装箱零开销；
- 反射注册类型自动携带类型哈希 + schema 版本：类型混淆/新版本显式拒绝，
  旧版本字段缺省回填；
- 文本后端（JSON/TOML/INI）与二进制后端共用同一 ADT，互不耦合。

## 9. 目录结构

```
src/infra/asset/
├── Asset.hpp/.cpp          信封与状态机(PAS2)
├── AssetManager.hpp/.cpp   运行时注册表 + 生命周期 + 异步加载
├── AssetCodec.* / AssetCache.* / AssetDatabase.*
├── ImportService.* / ImportSettings.* / ImportError.* / ResourceLimits.*
├── TypedSettings.hpp / DependencyRole.hpp / AssetError.hpp / AssetHandle.hpp
├── hash/ContentId.*        BLAKE3-256 内容身份
├── mesh/ scene/ material/  内置 IR
├── translators/            ITranslator + pas/obj/mtl 翻译器
├── pipeline/               Pipeline/IPipelineStep/ValidateMeshStep
├── texture/ datatable/ skeleton/ audiocook/ 域资产模块
├── cooktexture/ cookmesh/ 烹饪模块
└── pkg/                    .pkg 运行时包
tools/cooker/               离线烘焙 CLI(PictorCooker)
```

## 10. 测试

`tests/{asset,serde,datatable,cook,skeleton,pkg,audiocook,fontcook,basis}`，
自包含断言骨架（无第三方框架）：asset 套件覆盖 PAS2 信封拒收路径、
运行时 API（含异步加载六用例）、类型化设置、多产物；其余套件覆盖各域契约。

全量：`cmake --build build/msvc-debug --target <套件名>Tests`；
运行位于 `bin/`。

## 11. 快速上手

```cpp
// 导入(构建期/运行时同路径; 增量缓存自动生效)
auto Obj = pictor::AssetModule::self().importAndRegister("assets/models/sponza.obj");
if (auto const* Scene = Obj->as<infra::asset::SceneData>()) { /* 消费 */ }

// 异步加载(Future 式; 主循环每帧 doPollAsync)
infra::Future<AssetHandle> Handle = Manager.loadAsync(Url);
AssetHandle Loaded = co_await Handle;                 // 游戏协程内

// 异步加载(回调式)
Manager.loadAsync(Url, [](std::expected<AssetHandle, AssetError> Result) { /* … */ });

// 游戏内手工创建(不经导入管线)
AssetManager Manager;
auto Mesh = Manager.create("runtime/proc.mesh", EAssetType::Mesh, MeshData{...});

// 运行期修改 → 重编码 → 内容身份更新
Manager.mutate<MeshData>(*Mesh, [](MeshData& M) { M.Vertices[0].PositionX = 42.0f; });

// 持久化用户内容(.asset)
Manager.save(*Mesh, "saves/proc.asset");

// 删除(带依赖策略)
Manager.destroy("runtime/proc.mesh", EDeletePolicy::FailIfReferenced);
```
