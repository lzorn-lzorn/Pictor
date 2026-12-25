# MPMCQueue 与「C++20 重写版 ConcurrentQueue」对比评估报告

| 项目 | 内容 |
|---|---|
| 日期 | 2026-12-25 |
| 范围 | 对比 `src/infra/containers/MPMCQueue.hpp`（Vyukov 有界 MPMC 队列）与一份"基于 C++20 重写的 moodycamel::ConcurrentQueue 风格"单头文件实现 |
| 结论 | **`infra::MPMCQueue` 全面胜出**；重写版存在正确性缺陷，会静默丢数据，且其自带的示例程序无法通过编译 |
| 复现材料 | `/tmp/cqtest/`（`concurrentqueue.hpp`、`main.cpp`、`main2.cpp`），复现步骤见附录 A |

---

## 摘要

- 重写版**不能自洽编译**：缺 `<vector>`、`<mutex>` 头文件；`enqueue(T)` 与 `enqueue(const T&)` 重载对右值和左值调用均二义，其文档中的"使用示例"即编译反例。
- 仅做两处最小修复（补 include、删一个二义重载）后实测：**单生产者入队 1000 项，单消费者只能取出 32 项**，且取出的是最后写入的 32 项（992~999），其余 968 项被静默覆盖。
- 其文档中的 4 生产者 × 4 消费者示例，三次运行分别出队 `713 / 160 / 1004` 项（期望 4000），结果不具可重复性，`size_approx` 与出队数永远对不上。
- 根因：块链、块回收、消费者认领协议（CAS）均未实现——文档声称"保留原版核心架构"，代码与文档脱节。
- `infra::MPMCQueue` 是标准的 Vyukov 有界 MPMC 协议，内存序论证完整、编译期约束锁死误用、零分配、有界可预算，与本项目（任务注入、事件总线、渲染命令流、内存 quarantine 环）的"固定预算 + try 语义 + 上层信号量唤醒"架构天然契合。

---

## 1. 比较对象

### 1.1 对象 A：`infra::MPMCQueue`（本项目）

文件：[`src/infra/containers/MPMCQueue.hpp`](../src/infra/containers/MPMCQueue.hpp)

- 基于 Dmitry Vyukov 经典 Bounded MPMC Queue 算法；
- 完全无锁，基于 CAS 同步；
- **有界**：容量编译期确定，必须为 2 的幂（`requires` 约束，[L65-66](../src/infra/containers/MPMCQueue.hpp#L65)）；
- Cache Line 对齐，避免伪共享（[L96-98](../src/infra/containers/MPMCQueue.hpp#L96)）；
- 编译期 `static_assert` 锁死 nothrow 移动契约（[L69-74](../src/infra/containers/MPMCQueue.hpp#L69)）；
- 实际使用点：任务注入器（[WorkerPool.cpp:86-96](../src/infra/task/impl/WorkerPool.cpp#L86)）、事件总线（[EventBus.hpp:458](../src/infra/event/EventBus.hpp#L458)）、渲染命令流（[RenderScene.hpp:161](../src/mirfak/scene/RenderScene.hpp#L161)）、平台事件（[EventQueue.hpp:51](../src/infra/platform/impl/EventQueue.hpp#L51)）、内存 quarantine 环（[MemoryAllocEngine.hpp:502](../src/infra/memory/impl/MemoryAllocEngine.hpp#L502)）。

### 1.2 对象 B：「C++20 重写版 ConcurrentQueue」（评估对象）

单头文件，自称保留 moodycamel::ConcurrentQueue 核心架构（每生产者一个子队列、连续内存块、全局自由链表回收），并使用 C++20 `std::atomic::wait/notify` 实现阻塞包装。

---

## 2. 实证测试

### 2.1 测试环境

| 项 | 值 |
|---|---|
| 平台 | macOS（Apple Silicon arm64，Darwin 25.3.0） |
| 编译器 | Homebrew clang 22.1.8，C++20，`-O2 -pthread` |
| 标准库 | libc++（Apple） |
| 测试目录 | `/tmp/cqtest/`（仅系统临时目录，未触碰工作区） |

### 2.2 发现一：头文件不能自洽编译

原样编译失败，错误前 20 行：

```
In file included from main.cpp:1:
./concurrentqueue.hpp:277:10: error: no template named 'vector' in namespace 'std'
  277 |     std::vector<std::unique_ptr<SubQueue<T, Traits>>> subqueues_;
./concurrentqueue.hpp:283:10: error: no template named 'vector' in namespace 'std'
  283 |     std::vector<Block<T, Traits>*> allBlocks_;
./concurrentqueue.hpp:335:18: error: no type named 'mutex' in namespace 'std'
  335 |     mutable std::mutex subqueueAllocMutex_;
./concurrentqueue.hpp:290:18: error: no member named 'lock_guard' in namespace 'std'
  290 |             std::lock_guard lock(subqueueAllocMutex_);
```

### 2.3 发现二：示例程序编译不过（重载二义）

其文档"使用示例"里的 `q.enqueue(p * 1000 + i)`（右值）：

```
error: call to member function 'enqueue' is ambiguous
  207 |   bool enqueue(T item)          { ... }
  218 |   bool enqueue(const T& item)   { ... }
```

左值 `q.enqueue(v)` 同样二义。按值传递重载与 `const T&` 重载并存，对右值和左值都是完全匹配 → 无法决议。

### 2.4 测试方法（最小修复）

为运行算法本身，仅做两处不涉及算法的修复：

1. 文件顶部补 `#include <vector>`、`#include <mutex>`；
2. 删除 `bool enqueue(const T& item)` 重载（4 行），消除二义。

> 这两处"修复"本身即是缺陷证据：一个声称自洽的单头文件不能独立编译，其文档示例不能编译。

### 2.5 结果一：确定性数据丢失（单生产者）

测试 A：单生产者入队 1000 项 → join → 单消费者排空。三次运行结果一致：

```
[A] 入队 1000 项, 实际能出队: 32 项
[A] 出队序列前 8 项: 992 993 994 995 996 997 998 999
[A] 队列残留 size_approx = 967
[A] 判定: 数据丢失/损坏
```

解读：

- 入队 1000 项仅能取出 32 项（= `BLOCK_SIZE`）。**不是丢尾，而是丢头**：0~967 项在未被消费前就被后续元素 placement-new 覆盖；存活的是最后写入的 992~999。既不完整，也不 FIFO。
- `size_approx = 967` 而非 `1000 - 32 = 968`：`ConcurrentQueue::enqueue` 的 grow 路径 `return sq->enqueue(...)` 提前返回、跳过 `++approxSize_`，**首个元素永远不被计数**（967 = 1000 − 1 − 32）。计数协议自身也不自洽。

### 2.6 结果二：并发场景不可复现（其文档示例）

测试 B：其文档中的 4 生产者 × 1000、4 消费者示例，三次运行：

| 运行 | Total dequeued（期望 4000） | size_approx 残留 |
|---|---|---|
| 1 | 713 | 3283 |
| 2 | 160 | 3836 |
| 3 | 1004 | 2992 |

解读：

- 三次结果互不相同（160 vs 1004），无任何可重复性 —— 多消费者对同一子队列的 `headIndex` 认领没有 CAS（见 §3.1 缺陷 #3），同一元素被重复认领/重复销毁，计数随调度漂移。
- 生产者持续在**同一块内回绕覆盖**（缺陷 #1），槽位被反复"再发布"，消费者能反复读到槽位，故出队数可远超实际存活量（128）。
- 队列报告数千元素存在（size_approx 2992~3836），但这些元素**永远取不出来** —— 子队列层已判空，计数层仍高悬，两个状态彻底脱节。

---

## 3. 正确性分析

### 3.1 重写版缺陷清单（决定性）

| # | 位置 | 缺陷 | 后果 |
|---|---|---|---|
| 1 | `SubQueue::enqueue` | `offset = tail % BLOCK_SIZE`；块满不感知、不换块，`tailBlock` 永不前进 | 第 33 项起 placement-new **覆盖存活对象**（实测 1000 → 32；对非平凡类型是 UB 与析构泄漏） |
| 2 | `ConcurrentQueue::grow_subqueue` | 直接**替换** `tailBlock`，不链接旧块；`headBlock` 永远指向第一块 | 第二块起消费者永远读不到 |
| 3 | `SubQueue::dequeue` | `load(headIndex)` → 读数据 → 销毁 → `fetch_add(1)`，**认领无 CAS** | 多消费者同时认领同一元素：双重 move/双重析构（测试 B 三种结果即此） |
| 4 | `ConcurrentQueue::enqueue` | 先 `sq->enqueue` 后 `++approxSize_`，且 grow 路径提前 return 跳过计数 | 首项漏计（实测 967）；并发下消费者可在增量前出队 → `--approxSize_` 对 0 下溢成 `SIZE_MAX` |
| 5 | `allocate_block` | 多生产者并发 `allBlocks_.push_back` **无同步** | 数据竞争 UB |
| 6 | 全文 | `FreeList::push` **从未被调用**；`elementsCompletelyDequeued` 从未使用 | 文档声称的"块通过全局自由链表回收"不存在；块永不复用 |
| 7 | `BlockingConcurrentQueue::dequeue` | `hasItems_` 布尔 + `size_approx()==0` 复位 + `wait` 三步协议 | 经典 lost-wakeup 竞态；数据损坏时 `size_approx` 永不归零 → `wait(false)` 永不阻塞 → 无限空转 |
| 8 | 成员声明 | `emptyFlags[BLOCK_SIZE]{}` 初值为 `false`（协议中表示"非空"） | 消费者可读到未构造槽位（并发场景下暴露） |
| 9 | `~ConcurrentQueue` | 只 `free` 块内存，不销毁存活元素 | 非平凡类型元素泄漏 |
| 10 | `try_dequeue` | `lastConsumerIndex_` 非原子、多消费者竞写 | 数据竞争 UB（"只是启发式"在 C++ 内存模型下不豁免） |
| 11 | 头文件 | 缺 `<vector>`/`<mutex>`；按值 + `const T&` 重载二义 | 不能独立编译；文档示例即编译反例 |

此外其"与原版的关键差异"表中声称"保留 `emptyFlags`""语义一致""FreeList 回收"，与代码实际均不符。**这是最难维护的一类代码：小规模测试（每生产者 <32 项）能通过，上量后静默损坏。**

### 3.2 `infra::MPMCQueue` 的协议论证

标准 Vyukov 有界 MPMC 协议，每处内存序均有注释论证：

- **认领**：`seq` 读取用 `acquire`；位置抢占用 `EnqueuePos`/`DequeuePos` 的 **CAS**（[tryPush L127-162](../src/infra/containers/MPMCQueue.hpp#L127)、[tryPop L175-211](../src/infra/containers/MPMCQueue.hpp#L175)）——不存在重写版的双重认领。
- **发布**：数据写完再 `Sequence.store(pos + 1, release)`；消费者先 `acquire` 序列号再读数据——入队与出队间 happens-before 链路完整。
- **回绕**：`+Capacity` 序号协议正确区分空/满；容量 ≥2 且 2 的幂由 `requires` 编译期锁死。
- **回收**：有界 + 零分配 ⇒ **不存在 ABA 与内存回收问题**（无锁设计中最难的部分直接消失）。
- **异常安全**：`static_assert` nothrow 移动并写明理由——移动可能抛的入队会卡死槽位且异常越过无锁承诺边界；重写版对此无任何防护或诊断。
- 满/空判定与 `getSize/isEmpty/isFull` 的近似语义均有注释声明（仅调试/监控用），代码中的调用点也按此使用。

---

## 4. 多维度对比

| 维度 | `infra::MPMCQueue` | C++20 重写版 |
|---|---|---|
| 正确性 | 经典协议，内存序完整，可审计 | **有 11 项缺陷，实测静默丢数据**（§2、§3.1） |
| 容量 | 有界（编译期定容） | 名义无界，实际每生产者 1 块（32 项）即损坏 |
| 运行时分配 | 零分配 | 首块 `operator new` 在热路径；回收代码不存在 |
| 背压 | 满即 `tryPush` 返回 false，调用方有明确策略（Logger 丢弃、quarantine pop 腾位、submit 返回 false） | 无——入队永不失败，这正是损坏的来源 |
| 高扇入扩展性 | 共享 `EnqueuePos` CAS（Vyukov 队列已知瓶颈），几~几十生产者内足够 | 设计意图（每生产者子队列）本身正确，但**未实现** |
| 阻塞语义 | try 语义 + 上层 `counting_semaphore` 分层（[WorkerPool.cpp:86-96](../src/infra/task/impl/WorkerPool.cpp#L86)，已工作） | `hasItems_` 布尔协议有 lost-wakeup；损坏时无限空转 |
| API/契约 | `requires` 2 的幂、nothrow 移动 `static_assert`、`optional` 返回、`output_iterator` 概念、`consteval capacity`、失败时原值完好 | 契约为零；批量出队隐式要求 T 默认构造；文档与实现脱节 |
| 规模/可维护性 | ~150 行，协议逐步推演 | ~450 行，注释宣称"保留原版架构"实为空壳，审计成本更高 |
| 可移植性 | C++20；`_mm_pause`/`__yield` 有平台守卫 | C++20；`atomic::wait` 依赖 libc++/libstdc++ 支持；缺 include 不可独立编译 |

### 性能说明

未对重写版做基准测试——**对写坏数据的队列测吞吐没有意义**（跑得再快也是负资产）。对 `infra::MPMCQueue`：快路径零分配、环形数组连续、热成员 cache line 对齐；在本项目真实负载（每条队列 2~4 个生产者）下共享 CAS 远非瓶颈。

---

## 5. 三方参照：官方 moodycamel 原版

这不是"moodycamel vs Vyukov"的经典对决，因为评估对象并非原版。若换成官方 `cameron314/concurrentqueue`，才是**有取舍的较量**：

| | 官方 moodycamel | `infra::MPMCQueue` | C++20 重写版 |
|---|---|---|---|
| 容量 | 无界 | 有界 | 名义无界，实际损坏 |
| 高扇入 | 更强（每生产者子队列 + Token） | 共享 CAS，足够本项目负载 | 未实现 |
| 批量操作 | 真·批量入队/出队 | 仅批量出队 | 逐元素循环（语义一致但低效） |
| 内存 | 块分配/回收链，运行时分配 | 固定占用，零分配 | 每生产者 1 块，无回收 |
| 复杂度 | ~4500 行 | ~150 行 | ~450 行（空壳） |
| 适合场景 | 通用库、极端扇入、需无界 | **引擎内固定预算命令/事件/任务流** | 无 |

对 Pictor 的具体用途（任务 injector、EventBus、渲染命令流、内存 quarantine），**即便和原版比，`infra::MPMCQueue` 也是更合适的设计**；原版仅在需要无界语义或极端扇入时才值得引入。重写版在任何维度都不具备竞争力——它连"能用"都做不到。

---

## 6. 结论

1. **`infra::MPMCQueue` 更优**：正确性、内存可预测性、契约质量、与项目架构的适配度全面胜出。
2. 重写版不是"简化版 moodycamel"，而是**会静默丢数据的损坏实现**：其示例程序编译不过；仅补 include 并消除重载二义后，1000 项入队只能取出 32 项（且非 FIFO），并发示例三次跑出三种结果。
3. 若未来出现"几十个线程疯狂扇入一条队列"或"需要无界语义"的需求，正确选项是官方 cameron314 原版，或每线程本地队列 + 工作窃取，而非修复这份重写（其缺陷 #1~#6 修复量已接近重写整个队列）。

## 7. 给 `infra::MPMCQueue` 的可选改进（均不紧急）

1. `tryPush` 增加右值 / emplace 重载（当前要求左值，调用点需具名变量）；
2. 增加 `tryPushBulk` 批量入队；
3. Cell 之间加 padding 消除相邻 cell 伪共享（低优先级，仅在队列常近满时可能有感知）；
4. `getSize/isEmpty/isFull` 已标注近似，继续避免将其用于同步决策（现状已如此）。

---

## 附录 A：复现步骤

### A.1 材料

- 重写版头文件：即评估对象原文（转存于 `/tmp/cqtest/concurrentqueue.hpp`）；
- 测试程序：`/tmp/cqtest/main.cpp`（见 A.3）、`/tmp/cqtest/main2.cpp`（见 A.4）。

### A.2 步骤

```bash
cd /tmp/cqtest

# 1) 原样编译 —— 预期失败：缺 <vector>/<mutex>
clang++ -std=c++20 -O2 -pthread main.cpp -o cqtest

# 2) 补 include，再编译 —— 预期失败：enqueue 二义
printf '#include <vector>\n#include <mutex>\n' | cat - concurrentqueue.hpp > cq2.hpp && mv cq2.hpp concurrentqueue.hpp
clang++ -std=c++20 -O2 -pthread main.cpp -o cqtest

# 3) 删除 enqueue(const T&) 重载后编译运行
/usr/bin/sed -i '' '/bool enqueue(const T& item) {/,/^    }$/d' concurrentqueue.hpp
clang++ -std=c++20 -O2 -pthread main.cpp -o cqtest
for i in 1 2 3; do ./cqtest; done
```

预期输出见 §2.5、§2.6。

### A.3 `main.cpp`

```cpp
#include "concurrentqueue.hpp"
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

// 测试 A：单生产者入队 1000 项, join 后单消费者排空(确定性场景)
static void testA() {
    moodycamel::ConcurrentQueue<int> q;
    std::thread producer([&q] {
        for (int i = 0; i < 1000; ++i) q.enqueue(i);
    });
    producer.join();

    std::vector<int> got;
    int item;
    while (q.try_dequeue(item)) got.push_back(item);

    std::cout << "[A] 入队 1000 项, 实际能出队: " << got.size() << " 项\n";
    std::cout << "[A] 出队序列前 8 项: ";
    for (std::size_t i = 0; i < got.size() && i < 8; ++i) std::cout << got[i] << ' ';
    std::cout << "\n[A] 队列残留 size_approx = " << q.size_approx() << "\n";
    std::cout << "[A] 判定: " << (got.size() == 1000 ? "完整出队" : "数据丢失/损坏") << "\n\n";
}

// 测试 B：其文档示例(4 生产者 x 1000, 4 消费者)
static void testB() {
    moodycamel::ConcurrentQueue<int> q;
    std::vector<std::thread> producers;
    for (int p = 0; p < 4; ++p) {
        producers.emplace_back([&q, p] {
            for (int i = 0; i < 1000; ++i) q.enqueue(p * 1000 + i);
        });
    }
    std::atomic<int> total{0};
    std::vector<std::thread> consumers;
    for (int c = 0; c < 4; ++c) {
        consumers.emplace_back([&q, &total] {
            int item;
            while (q.try_dequeue(item)) total.fetch_add(1, std::memory_order_relaxed);
        });
    }
    for (auto& t : producers) t.join();
    for (auto& t : consumers) t.join();
    std::cout << "[B] 示例程序: Total dequeued = " << total.load()
              << " (注释期望 4000), size_approx = " << q.size_approx() << "\n";
}

int main() { testA(); testB(); return 0; }
```

### A.4 `main2.cpp`（左值二义性验证）

```cpp
#include "concurrentqueue.hpp"
int main() {
    moodycamel::ConcurrentQueue<int> q;
    int v = 5;
    q.enqueue(v);   // 左值调用, 预期 ambiguous
}
```
