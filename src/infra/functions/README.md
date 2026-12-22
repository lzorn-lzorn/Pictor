# infra::IntrusivePtr — 侵入式引用计数智能指针

头文件 only 的 C++20 智能指针, 语义与 API 对齐 `boost::intrusive_ptr` (Boost 1.87).
独立实现, 未复制 Boost 源码 (无 Boost Software License 义务), 但 ADL 计数协议与 Boost
**完全一致**, 双方计数器与指针类型可直接互操作。使用方式:

```cpp
#include <infra/functions/IntrusivePtr.hpp>

struct Texture : infra::intrusive_ref_counter<Texture> { /* ... */ };

infra::IntrusivePtr<Texture> First(new Texture());      // 引用计数 0 -> 1
infra::IntrusivePtr<Texture> Second(First);             // 计数 +1
Second.reset();                                         // 计数 -1
// First 析构时计数归零, 自动 delete
```

## 1. 核心设计

- `IntrusivePtr<T>` **只保存一个 `T*` 成员**: `sizeof(IntrusivePtr<T>) == sizeof(T*)`,
  无分离式控制块、无额外堆分配、不使用 `std::shared_ptr`。
- 引用计数通过**非限定调用 (ADL)** 访问用户提供的
  `intrusive_ptr_add_ref(T*)` / `intrusive_ptr_release(T*)`——不限定命名空间,
  不要求 `T` 继承任何基类; 协议函数必须位于 `T` 的关联命名空间。
- 计数规则: **拷贝 +1, 移动 +0, 析构/reset -1**; 赋值走 copy-and-swap,
  因此自赋值、`reset(get())` 均安全 (临时对象先 +1 再与旧引用相抵)。
- `add_ref = false` 表示**接管**调用方已持有的引用, 不增加计数。典型用法:

  ```cpp
  T* Raw = First.detach();                    // 交出指针与引用, 计数不变
  infra::IntrusivePtr<T> Second(Raw, false);  // 接管, 计数不变
  ```

## 2. API

### IntrusivePtr<T>

| 成员 | 说明 |
| --- | --- |
| `IntrusivePtr()` / `IntrusivePtr(nullptr_t)` | 空指针, `constexpr` |
| `IntrusivePtr(T*, bool AddRef = true)` | 从裸指针构造; `AddRef=false` 接管已有引用 (隐式, 对齐 Boost) |
| 拷贝 / 移动构造与赋值 | 拷贝 +1; 移动 +0 并清空源 |
| `IntrusivePtr(IntrusivePtr<U> const&/&&)` / 对应赋值 | `U*` 可转换为 `T*` 时的兼容转换 (C++20 `requires` 约束) |
| `~IntrusivePtr()` | 持有则 -1 (归零时由 `release` 负责 `delete`) |
| `reset()` / `reset(T*, bool AddRef = true)` | 释放当前引用 / 替换为新指针 |
| `get()` | 取裸指针, `constexpr` |
| `detach()` | 交出裸指针并放弃所有权, 不改变计数 (对齐 Boost 1.80+) |
| `operator*` / `operator->` | 解引用; **空指针为 UB** (与 Boost 一致, 零开销) |
| `explicit operator bool` | 非空判断, `constexpr` |
| `swap(IntrusivePtr&)` | 只交换裸指针, 不触碰计数, `constexpr` |

自由函数 (均位于 `infra`): `swap`、比较运算符 (`==`、`!=`、`<`、`<=`、`>`、`>=`、
`<=>`; 覆盖 智能指针/智能指针、智能指针/裸指针、智能指针/`nullptr` 的组合)、
`static_pointer_cast` / `const_pointer_cast` / `dynamic_pointer_cast`
(失败返回空指针, 不产生引用)。另提供 `std::hash<infra::IntrusivePtr<T>>` 特化
(哈希裸指针地址, `constexpr`), 可直接用于无序容器。

`constexpr` 说明: 全部不触碰计数的操作 (默认/空指针构造、移动、`get`/`detach`/`swap`、
比较、哈希) 与空指针路径上的构造/析构/赋值可在编译期求值; 非空指针的增/减计数依赖
用户的 `add_ref`/`release`, 只能在运行期执行。

### intrusive_ref_counter / IntrusiveRefCounter

```cpp
template <typename Derived, bool ThreadSafe = true> class intrusive_ref_counter;
template <typename Derived, bool ThreadSafe = true> using IntrusiveRefCounter; // 大驼峰别名
```

CRTP 计数基类, 与 `boost::intrusive_ref_counter` 协议一致: 计数从 **0** 开始;
拷贝构造把计数**重置为 0**、拷贝赋值不传播计数 (因此对象被引用期间不应拷贝/移动
对象本体); 析构为 `protected`, 只能经 `intrusive_ptr_release` 以
`delete static_cast<Derived const*>(...)` 销毁。派生类**无需写任何函数**:
ADL 经基类所在命名空间 (`infra`) 找到对应的 `intrusive_ptr_add_ref` /
`intrusive_ptr_release`。成员 `use_count()` 查询当前计数 (保留 Boost 拼写,
仅诊断用途)。

- `ThreadSafe = true` (默认): `std::atomic<uint32_t>` 计数, 增 `relaxed`,
  减 `acq_rel` (归零时释放语义), 跨线程共享安全;
- `ThreadSafe = false`: 普通 `uint32_t`, 零原子开销, **仅限单线程**。

## 3. 线程安全边界

- `IntrusivePtr` 自身**不加锁**。
- 同一 `IntrusivePtr` 对象被多线程并发修改是数据竞争 (规则同 `std::shared_ptr`);
  并发只读同一个对象是安全的。
- 不同 `IntrusivePtr` 对象共享同一被指向对象时, 跨线程拷贝/释放的安全完全由
  `intrusive_ptr_add_ref` / `intrusive_ptr_release` 的实现保证——使用
  `intrusive_ref_counter<Derived, true>` 即满足; 非原子计数只能单线程使用。
- `use_count()` 仅诊断用途: 并发下读取值与后续动作之间计数可能已变化。
- 被指向对象自身的数据成员无任何保护, 由使用方负责同步。

## 4. 与 boost::intrusive_ptr 的差异

| 项 | Boost 1.87 | 本实现 |
| --- | --- | --- |
| 实现来源 | — | 独立实现, 未复制 Boost 源码 |
| ADL 协议 / 计数语义 | `intrusive_ptr_add_ref` / `intrusive_ptr_release` | 完全一致, 可互操作 |
| 接口 | 构造/拷贝/移动/赋值/reset/detach/get/比较/指针转换 | 一致 |
| `noexcept` | 部分成员未标注 | 全部标注; **要求 `add_ref`/`release` 为 `noexcept`** (否则 `terminate`) |
| `constexpr` | 无 | 空指针路径上的操作可编译期求值 |
| 转换约束 | SFINAE (`enable_if`) | C++20 `requires` + `std::convertible_to<U*, T*>` |
| `std::hash` | 不提供 | 提供特化 |
| 非成员 `swap` | 不提供 | 提供 |
| `IntrusiveRefCounted` concept | 无 | 提供, 供 `static_assert` 自查 |
| 计数器 | `intrusive_ref_counter<Derived, CounterPolicyT>` | `intrusive_ref_counter<Derived, bool ThreadSafe = true>` (另有大驼峰别名); 计数类型 `uint32_t` vs `unsigned int`; 内存序相同 |
| 比较运算符 | `==`/`<=>` 等 | 覆盖相同组合 (含 `nullptr`) |

`const T` 支持: `IntrusivePtr<Widget const>` 可用; 协议函数需提供接受
`Widget const*` 的重载, 计数成员需为 `mutable` (参照本目录测试中的
`counting::Widget`)。`IntrusivePtr<const T>` 不可转换回 `IntrusivePtr<T>`
(不能丢 const, 编译期拒绝)。

## 5. 循环引用

不提供 `weak_ptr` (侵入式计数无法实现弱引用)。`A` 与 `B` 互相持有
`IntrusivePtr` 会形成引用环, 计数永不归零, 造成**内存泄漏**。规避方式:

- 所有权单向化: 父 → 子用 `IntrusivePtr`, 子 → 父用裸指针;
- 在明确的生命周期点手动打破环 (如 `reset()` 回指指针);
- 使用外部所有权 (如容器) 代替环内互指。

## 6. 限制

- 不支持数组 (`IntrusivePtr<T[]>`): 无 `operator[]`, 语义未定义。
- 空指针 `operator*` 为 UB (零开销, 与 Boost/`unique_ptr` 一致)。
- `add_ref`/`release` 必须 `noexcept` 且由 `release` 负责 `delete`;
  二者经 ADL 找到, 找不到时用 `static_assert(infra::IntrusiveRefCounted<T>)`
  可得到更清晰的诊断。
- `reset(Pointer, false)` 要求 `Pointer` 的引用确属调用方且未由本对象持有;
  `reset(get(), false)` 会把自身持有的引用误判为"接管对象"而释放, 属契约错误。
- `intrusive_ref_counter` 的派生类必须可经基类指针 `delete` (析构通常为 public),
  且在 `release` 实例化点完整可见。
- 被引用期间不要拷贝/移动被计数对象本体 (计数会被重置为 0)。

## 7. 测试与 sanitizer

测试位于 `tests/functions/IntrusivePtrTests.cpp` (仓库 testkit, 无第三方框架),
覆盖: `sizeof` 静态断言、ADL 计数器的构造/拷贝/移动/赋值/reset/swap/detach/
析构计数、`add_ref=false` 接管、`reset(get())`、自赋值、`nullptr` 比较、
派生/基类转换与指针转换助手、`intrusive_ref_counter` 原子/非原子冒烟、
8 线程并发拷贝冒烟、`std::hash` 与无序容器、编译期 `constexpr`/`noexcept`/
转换约束断言。

```bash
# 仓库内 (测试目标 EXCLUDE_FROM_ALL):
cmake -S . -B build -DPICTOR_BUILD_TESTS=ON
cmake --build build --target IntrusivePtrTests
ctest --test-dir build -R IntrusivePtrTests

# sanitizer (GCC/Clang):
cmake -S . -B build-asan -DPICTOR_BUILD_TESTS=ON -DINTRUSIVE_PTR_SANITIZE=address,undefined
cmake --build build-asan --target IntrusivePtrTests
```

`INTRUSIVE_PTR_SANITIZE=address,undefined` 对 GCC/Clang 注入
`-fsanitize=address,undefined`; 对 MSVC 注入 `/fsanitize=address` (需安装
Visual Studio 的 "C++ AddressSanitizer" 组件, UBSan 在 MSVC 上不可用,
请用 GCC/Clang 运行 `address,undefined`)。

可选 Boost 对照用例 (`BoostIntrusivePtrInterop`): 当 include path 中存在
`<boost/intrusive_ptr.hpp>` 与 `<boost/smart_ptr/intrusive_ref_counter.hpp>`
时经 `__has_include` 自动启用, 验证 infra 计数器类型可直接由
`boost::intrusive_ptr` 管理 (反之亦然) 且两者布局一致。
