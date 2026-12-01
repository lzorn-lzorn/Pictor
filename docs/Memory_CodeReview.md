# Pictor CPU 内存分配器审查

审查对象：当前工作树（含已有的未提交修改），macOS arm64，2026-12-01。按默认/诊断分支检查了门面、STL/PMR、全局替换、TLS、中央池、页表、VM、观察器与现有测试。以下“高”表示在相应配置下可能破坏内存安全、挂死或影响正常业务调用，不代表已在线上复现。

**发布判断：暂不作为整个引擎的默认全局堆。** 本地小块命中可不取共享锁，页表查找使用原子读；补货、span 迁移、页获取、dedicated 表和启用观察器后的广播都可能取锁。准确的契约是“支持多线程、TLS 快路径、分片慢路径”，不是端到端 lock-free，更不是有界延迟。音频回调、渲染提交等不能阻塞的路径应使用预留容量，不依赖通用堆补货。

## 修复结论与验证

下表中的初审缺陷均已在工作树中处理。当前 span 反查使用共享索引锁保护描述符生命周期，不应再描述为无锁读取整个 span；外借块的所有权仍必须由调用方遵守。

|初审项|修复后的契约|
|---|---|
|span 状态与复用|released 状态与分片内链表标志分离；查表、读取和反注册遵守同一读写锁协议，不再从 TLS 持有长期裸 hint。|
|guard 与无尺寸释放|以实际块或映射容量核对用户地址、头部与 guard 范围；有/无尺寸释放共用校验、poison 和隔离流程。|
|观察器|快照缓冲在 detector 锁外扩容；禁用订阅后旧快照不能启动新回调。外部解绑等待在途回调，回调内解绑返回 false 时不能立即析构，须从回调外完成解绑。|
|计量|统计用观察到的 requested bytes 配对；有观察器的 resize 走分配/复制/释放，释放事件先于地址重新可用。VM 分别报告成功操作累计量、当前 reserved 与丢事件数；经有界队列在帧边界投递，commit 流量不等于 RSS。|
|缓存、退出、配置|freelist 使用宽计数，deferred 不依赖窄计数；按有界批次清空。首次进入隔离区登记线程退出清理。`configure` 对零 refill 或晚配置返回 false；`getConfig()` 可读出生效配置。|
|页与大页|VM 先校验原始范围，拒绝零长度、未对齐起点及越界；共享页区只用系统页。显式大页仅用于独占整块映射，释放时不进入普通 decommit 缓存。|

验证环境为 macOS arm64、原生 Clang 22、全局 new/delete 替换开启；从当前源码重建，均运行无过滤的 `InfraTests test`，不包括性能基准：

|配置|单元用例|失败 / 错误|
|---|---:|---:|
|Debug，guards + UAF 开|201|0 / 0|
|Release，guards + UAF 关|194|0 / 0|

另以 TSan 单独运行 [span 并发回归](../tests/memory/SpanLifetimeTests.cpp)，关闭全局替换，233 项检查通过，无 TSan 诊断。[缓存边界](../tests/memory/CacheCountTests.cpp) 定向回归通过 ASan/UBSan。[接口契约](../tests/memory/MemoryContractTests.cpp) 已纳入完整目标。本次没有 Windows/Linux 真大页实机结果，也未测量引入共享索引锁后的帧尾时延；这两项仍是启用引擎默认堆前的验收工作。

## 初审发现（历史记录，按优先级）

|级别|证据与后果|建议修复及放行条件|
|---|---|---|
|高：span 状态竞争|[probeBlock](../src/infra/memory/detail/CentralPool.cpp#L647) 无锁读取 [StateFlags](../src/infra/memory/detail/MemSpan.hpp#L69)，[setPartial](../src/infra/memory/detail/MemSpan.cpp#L152) 等持 shard 锁改写同一个非原子字节。即便用户释放的是合法活块，另一线程也能改变同 span 的链表状态。|将锁内链表标志与对读者发布的状态分开。先用 TSan 检查同 span 并行补货/释放，再验证下项生命周期协议。只换成 atomic 不足以修复下一项。|
|高：span 描述符复用缺少读者保护|[retire ring](../src/infra/memory/detail/CentralPool.cpp#L396) 延后一定次数再复用；[findSpanHinted](../src/infra/memory/detail/CentralPool.cpp#L517) 先解引用长期缓存的裸 hint。经过 N 次退休不等于所有读者已退出，hint 也未必仍与当前批次同属一个 span。|先取消未经验证的长期 hint；对合法块证明“任何外借块都阻止 span 退休”。若还承诺并行反查无效地址，需把查表、验证和最后一次访问纳入同一个 epoch/hazard 读区间，或在稳定索引锁下完成。用屏障暂停读者并推动其他线程回收超过一圈，再恢复。|
|高：诊断元数据不能作为边界真值|[applyHeaderSizeToContext](../src/infra/memory/detail/MemoryAllocEngine.cpp#L110) 信任 magic 匹配的块头长度，[destroyLayout](../src/infra/memory/detail/MemoryAllocEngine.cpp#L689) 据此扫描/poison。页表命中只能证明地址落在 span，不证明它是分配时返回的用户首地址。|以真实块容量、预期用户偏移、固定 guard 长度做减法式边界检查，失败时只发事件，不再访问用户范围。Release 不应承诺识别任意 interior pointer、double free 或已复用的旧指针；需要此承诺时加独立分配状态/代际。|
|高：观察器快照死锁及解绑生命周期|[getLeakSnapshot](../src/infra/memory/detail/MemoryVisibility.hpp#L110) 持 detector 锁扩容默认 vector；启用全局 new、detector 已绑定且有活记录时，分配事件回调再取同一把锁。[unbind](../src/infra/memory/detail/MemoryCommon.hpp#L513) 则只替换列表；正在广播的旧列表仍持观察者裸指针。|诊断缓冲使用独立且可释放的未跟踪资源，避免锁内进入全局分配。解绑明确区分停止订阅与等待在途回调，支持回调内退订而不等待自身。过渡期仅在工作线程停稳后解绑、销毁。分别做带超时的快照测试与阻塞回调/解绑测试。|
|高（平台条件）：大页区域与子分配粒度不一致|[PageAllocator](../src/infra/memory/detail/PageAllocator.cpp#L226) 按系统页切 span，[VM](../src/infra/memory/detail/VirtualMemory.cpp#L215) 按 region 页大小分别向上舍入偏移和长度。若真的获得 huge page，保护/回收范围可能落到邻居。Windows 的大页 reserve 缺少 `MEM_COMMIT`；macOS 普通页测试不能验证该分支。|未实现物理大页占用计数前，禁止对子分配 region 使用显式大页；仅对整块独占分配尝试。平台测试必须验证实际 `HugePage`，检查相邻活 span 在回收后仍可读写，以及大页不可用时的回退。|
|中：无尺寸释放绕开守卫|[deallocateUnknown](../src/infra/memory/detail/MemoryAllocEngine.cpp#L292) 对小块只读 header，随后直接放回 TLS；普通 unsized delete 不执行 sized 路径的 guard 检查、poison 和 quarantine。|通过可信边界校验后复用共同的释放尾部；覆盖普通、数组、对齐和 nothrow 对应释放，而非只测分配/释放计数。|
|中：计量不闭合|[reallocate](../src/infra/memory/MemoryAllocator.hpp#L231) 原地改变请求尺寸而无 resize 事件；缩小后释放可留下虚假的 live bytes。无头 Release 的无尺寸 free 用 class 大小，分配事件却可按用户大小计。[VM 后端事件](../src/infra/memory/detail/VirtualMemory.cpp#L54) 定义了发射器但未接入操作。|区分 requested、usable、reserved、committed、resident；以同一口径加减。按需维护精确跟踪表并产生 resize 事件，否则明确标估算。不能把未采集的数显示为真实的 0。|
|中：缓存极值与线程退出|[FreeList](../src/infra/memory/detail/FreeList.cpp#L11) 先加 16 位计数再由 TLS 判断 spill；上限 65535 且 byte budget 足够时会回绕。零 refill 使空缓存不能补货。[线程退出](../src/infra/memory/detail/ThreadCache.cpp#L18) 依赖 TLS slot，纯 Persistent 线程可进入 quarantine 却未初始化该 slot。|配置入口拒绝无效组合，放宽计数类型或入链前 spill；把退出登记绑定到首次使用任意延迟回收机制。测试极限配置、短命线程，且不要显式调用退出钩子掩盖问题。|
|中：启动配置、VM 参数边界|[configureBeforeFirstUse](../src/infra/memory/detail/MemoryAllocEngine.cpp#L75) 在单例构造后静默返回；全局 new 默认开启，`main` 前即可抢先初始化。VM 的 offset/length 在校验前做 unchecked alignup，非对齐起点还会被向上跳过。|把初始化状态和生效配置做成可查询契约，晚配置显式失败；插件不可单独初始化另一份堆。VM 先校验原始范围，明确要求页对齐或正确覆盖整个区间；不要对共享大页任意扩张 decommit。|

## 首轮修复与证据

|修复|证据/验证|
|---|---|
|[引擎分配入口](../src/infra/memory/detail/MemoryAllocEngine.hpp#L225) 调用已更名的模板|先前原生编译报 `allocateRawBlock` 未声明；修复后 Default/Transient/Persistent 均可实例化。|
|[BootstrapArena](../src/infra/memory/detail/BootstrapAllocator.cpp#L6) 按实际地址预留 padding，防止容量取整和元素数乘法回绕；CAS 竞争不再八次后报告 OOM|独立探针交替申请 3 字节及 64/256/4096 对齐块，检查地址和极限请求，已通过。|
|[页表](../src/infra/memory/detail/PageTable.hpp#L58) 传播登记失败，竞争发布 L2 的失败方 acquire；[中央池](../src/infra/memory/detail/CentralPool.cpp#L460) 撤销部分登记|已检查上层失败分支归还 backing pages 和描述符；编译通过，尚未做元数据 OOM 注入。|
|[realloc](../src/infra/memory/MemoryAllocator.hpp#L231) 按包含 header/guards 的布局比较 size class|guards+UAF 独立探针：513 → 640 字节，前缀保留、新长度可写、释放并 flush，已通过。|
|[PageAllocator 析构](../src/infra/memory/detail/PageAllocator.cpp#L39) 在销毁 shard 前解锁；[VM 回退](../src/infra/memory/detail/VirtualMemory.cpp#L207) 提交失败时撤销预留并返回空|语法检查通过；未做 OS commit 失败注入，不宣称验证了所有平台分支。|
|[全局 new](../src/infra/memory/detail/StandardNewDelete.cpp#L34)、[STL/PMR](../src/infra/memory/MemoryAllocator.hpp#L647) 不把引擎共享零字节哨兵直接暴露给标准接口|链接真实替换层的探针验证两个活的 `operator new(0)` 地址不同、零长度 256 字节对齐、等价 PMR 实例跨实例释放。引擎门面的老语义不变。|

[首轮回归测试](../tests/memory/MemoryAllocatorTests.cpp) 涵盖混合 bootstrap 对齐、guarded realloc 边界及全局零长度唯一性。首轮验证受错误的 `clang-cl` kit 阻断；后续已使用原生 `clang++` 完成两种配置的整个单元套件，结果见上表。

## 性能：先测哪条路径

|候选瓶颈|判别指标|证实后再做的优化|
|---|---|---|
|TLS refill/spill、跨线程释放后内存积在消费者|生产者分配/消费者释放，交换两者角色；每线程/类缓存字节、refill 次数、P99.9 和峰值 RSS|为 remote free 批量回流至 owner shard；按实际热度调 refill 和总预算，低内存时允许主动 drain。比较吞吐收益与新增原子争用。|
|每 class × shard 保留 empty span，其他分片仍新建；页分配在锁内扫描空闲段|场景卸载后 committed/retained 曲线、每次找页扫描长度、锁等待、VM 调用数|引入全局缓存水位和带滞后的 trim，优先复用可用空 span；只有扫描成为主因时才增加按长度分桶的索引。|
|页表首次竞争可重复申请不可回收的 2 MiB L2；首次触页/诊断广播污染帧尾延迟|并行冷启动与稳定运行分开测；bootstrap 常驻、首次触页、开关观察器的帧时差|每槽单创建者或预建热点区；预热要包含实际触页。遥测改为每线程预留缓冲、批量导出，避免在分配锁内符号化或 I/O。|

基线：同机同编译参数，对比系统堆（全局覆盖关闭）和 Pictor，单线程和直到物理核数的多线程，分别跑固定 class、真实 trace 混合、边界大小、高对齐、跨线程、场景反复加载卸载。记录 CPU/页大小、guards/统计状态、冷/热样本、吞吐、P50/P99/P99.9、帧峰值、请求字节与实际提交量。不仅测“分配后立即由同线程释放”。只有改善目标帧预算且内存峰值可接受才合入优化。

## 引擎架构与现在的准备

维持三层边界：**平台页后端 → 通用 CPU 堆 → 按生命周期的资源**。STL、PMR、全局 new 是入口，不是生命周期策略。保留现有通用分配器作为 fallback；`Transient` 目前是路由提示，帧号是遥测元数据，二者均不构成“整帧可回收”的证明。

|资源/责任|目标设计|现在就做的准备与验收|
|---|---|---|
|帧、任务、临时 scratch|每个在途帧有独立 arena；worker 取本地 chunk 做 bump。明确哪个 job group 最后读取；CPU job 完成才 reset。若上传数据被 GPU 异步读取，跟踪相应 queue fence，不能只等下一帧或固定 N 帧。|先画出一帧内数据最后使用者及跨帧逃逸点；用显式 `memory_resource&` 传给临时容器，不替换进程默认 PMR。非平凡析构必须先执行或禁止放入 bulk-reset arena。测试慢 worker、GPU 延迟和帧槽耗尽策略。|
|长期资源与对象池|资源加载、场景、编辑器按域选 heap/pool；typed slab 负责对象构造/析构，底层只供对齐存储。稳定 handle 用 slot+generation，清空池不意味着外部裸指针有效。[已有 ObjectPool](../src/infra/containers/ObjectPool.hpp#L255) 可从 allocator rebind 接入，但 trivial 路径占用位图仍用默认 allocator。|先做计数型 allocator 集成测试：块与辅助元数据的归属、过对齐 T、构造异常回滚、清空析构次数、跨线程归还。默认线程归属和同步策略写进契约，不因底层堆支持多线程就宣称对象池线程安全。|
|GC 管理域|只管理显式注册的脚本/引擎对象，普通 C++ 继续 RAII。GC 层持 root/handle、类型遍历和写屏障，不扫描通用堆猜指针。优先非移动、分步 mark/sweep；移动要先解决所有裸指针、pin 和外部引用。|先定义根集合、线程 safepoint、跨域强弱引用与主线程析构队列；把 GC 暂停和每帧增量预算写入验收。GPU 资源释放进入 fence 队列，不在 GC finalizer 中直接销毁。|
|遥测、泄漏、越界|分层预算：每线程计数 → 每域快照 → 按需采样调用栈；诊断不走被观察的堆。开发构建使用 guard/poison/quarantine，CI 加 ASan/TSan；sanitizer 模式先禁全局替换，另测自定义堆的标记支持。|稳定定义 domain/tag/resource ID、请求值/实际值、丢事件数与采样比。分开统计 pool 空闲、TLS、隔离区、bootstrap、活对象；关卡前后做差分，不能把整个常驻缓存都判泄漏。报告输出和上传移出热线程。|
|平台、插件和资源压力|CPU heap、GPU device-local heap、upload/readback 分开预算；跨 DLL/动态库显式配对 allocate/free，禁止不同 CRT/allocator 混放。NUMA 本地性是策略，不是假定每个平台都执行绑定。|先列出插件卸载、热重载、线程退出、静态析构的停机顺序：停生产、等 job/fence、drain、采快照、卸观察器、销毁资源。定义软预算（回收缓存/降级）、硬预算（失败且保持旧对象有效）、预留不分配的 OOM 诊断路径。|

## 合入顺序

1. **先守住正确性**：修复或隔离 span 生命周期、诊断重入及大页路径；用可暂停的并发测试、VM/元数据失败注入、4 KiB/16 KiB 页、多平台编译和不同全局替换配置放行。无 sanitizer 报警是必要证据，不是并发正确性的证明。
2. **再接一个真实子系统**：先选显式 PMR 的资源加载或单一对象池，记录场景加载、稳定帧、卸载三个阶段的预算与系统堆基线。暂不以全局替换覆盖所有第三方库。
3. **最后扩展生命周期策略**：有 job/fence 契约后接帧 arena；有 root/handle 契约后考虑 GC。以帧尾时延、峰值提交量和场景卸载后残留为验收，而不是以新增 allocator 类型数为目标。