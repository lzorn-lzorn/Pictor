# Pictor
Pictor 是一个游戏引擎框架, 其设计的基础高度模块化, 即不强迫开发者使用他本不需要的功能.
不同的 engine 其实暗示了不同的游戏类型和开发流程, Pictor 不会强制要求这一点, 即便我们也提供了编辑器和引擎模块, 但是他们都是使用基础模块构建的, 也可以通过编译选项而关闭

# 命名规范
函数命名, 变量命名, 文件命名要有描述性, 少用缩写. 对于特殊前缀应该提前约定

## 代码命名
### 类型, TypeTrait, Concept
类型, TypeTrait 表示类型语义使用大驼峰. 
对于 Concept 使用 蛇形命名法, 并且有两种语义: 
1. 纯名词或者名词性短语 用于表示一种分类.
2. 形容词表示 xxx化, 具有xxx能力的 -able, -ible, -ile 后缀.
除非与标准库兼容的 `using value_type = xxx;` 使用与标准库兼容的名称
```Cpp
template <typename Ty>
struct TypeA {
    using pointer = Ty*;
    using const_pointer = const Ty*;
    using value_type = Ty;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;

    using Tarits = Ty::Tarits;
};
```
使用特定的字母开头用于表示该类的特殊作用:
- I- : 接口类
- E- : 枚举

### 函数形参, 局部变量, 成员变量
全局常量, 函数形参, 变量, 成员变量表示值语义使用大驼峰命名. 表示名词语义.
注意: 不要使用 `_` 结尾, 要使用更具有语义性的命名方案. 例如 类名相对变量名更一般, 而变量名应该更具体, 但是不要用下划线结 尾

```Cpp
constexpr int32_t MaxSupportedNumber = 100; 
```
对于全局变量使用 G- 开头
```cpp
enum class EState {
    Start,
    End,
    Hold
};
```
并且应该使用 `enum class` 而不是 `enum`
使用特定的字母开头用于表示该值的特殊作用:
- G- : 全局对象

对于变量类型的修饰例如 `const`, 应该写在 类型右侧, 例如 `int32_t const&`. 不需要写 `std::size_t` 直接写 `size_t` 即可
对于 `int` 应该写明具体是几位 int, 例如 `int32_t`, `uint16_t` 也均不需要写 `std::`

### 函数, 成员函数, lambda
函数, 成员函数, lambda 使用小驼峰且动词, 介词, 动词短语开头, 表示动作.
常见的情况:
- 表示获取语义使用 get 开头, 如果可以使用一个名词则可以省略函数名, 例如 `std::string name()` 此时 get- 可以省略; get 语义会暗示复杂度为 `O(1)`;
- 表示查找语言使用 find 开头, 同时其暗示复杂度至少为 `O(n)` 
- 表示执行语义使用 do 开头, 例如返回 `void` 或者 C 风格将返回值存入参数中的情况
- 表示谓词使用一般疑问词开头, 例如返回 `bool`, 或是 `std::optional` 的函数, 不完全如此, 主要参考语义
- 表示转换语义可以使用 as 开头
api 完整注释格式:
```
/**
 * @brief API 行为
 * @tparam 泛型类型参数, 含义;
 * @param 参数1 含义; 有效输入范围
 * @return 返回值含义和有效返回范围
 * @note 注意事项
 */
```
如果返回值为 `void` 则无需写 `@return`, 参数也是同理. 

### API 设计
其总体原则为 **将运行时错误尽可能提升至编译期**. 同时要使用更解耦的方式. 对函数而言, 应该使用模板对 API 行为进行
约束. 例如
```cpp
template <typename ForwardIteratorType,
    typename std::enable_if_t<std::is_base_of_v<std::forward_iterator, ForwardIteratorType>>* = nullptr, // 约束迭代器类型
    typename std::enable_if_t<std::is_same_v<ForwardIteratorType::value_type, MuValueType>>* = nullptr // 约束迭代器值类型
>
void doForeach(ForwardIteratorType Begin, ForwardIteratorType End) noexcept
{
// ...
}
```
或者
```cpp
template <typename ContainerType,
    typename ForwardIteratorType = ContainerType::const_iterator, // 约束访问权限
    typename std::enable_if_t<std::is_base_of_v<std::forward_iterator, ContainerType::iterator>>* = nullptr, // 约束迭代器类型
    typename std::enable_if_t<std::is_same_v<ContainerType::value_type, MuValueType>>* = nullptr // 约束迭代器值类型
>
void doForeach(ContainerType Container) noexcept
{
// 内部使用 Container.begin(), Container.end()
}
```
如果支持 C++20 则应该使用 `require` 子句已经 `ranges`
```cpp
template <typename ForwardIteratorType>
    requires std::forward_iterator<ForwardIteratorType>
          && std::same_as<std::iter_value_t<ForwardIteratorType>, MuValueType>
void doForeach(ForwardIteratorType Begin, ForwardIteratorType End) noexcept
{
    // ...
}
```
或者
```cpp
template <typename ContainerType,
          typename ForwardIteratorType = typename ContainerType::const_iterator>
    requires std::forward_iterator<typename ContainerType::iterator>
          && std::same_as<typename ContainerType::value_type, MuValueType>
void doForeach(ContainerType Container) noexcept
{
    // 内部使用 std::ranges::begin(Container), std::ranges::end(Container)
}
```
### 命名空间
命名空间 (namespace) 应该使用 **一个小写单词** 表示. 虽然你不需要吝啬命名空间的使用, 但
也应该确实其含义以免多级命名空间过长的情况, 大致控制在三级(不用非要用满三级):

**主名称空间::系统名称空间::内部模块名称空间**

引擎的根命名空间为 `pictor::`, engine / game 模块及其组件均以其开头, 例如渲染模块为
`pictor::render`, 平台抽象为 `pictor::platform`.
infra 基础模块经 2026-12-12 重构提升为与 engine / game 平级的独立模块, 使用顶层命名空间
`infra`(不带 `pictor::` 前缀), 对外 API 直接暴露在 `infra` 下(如 `infra::GId`、`infra::AllocatorFacade`).
对于一个模块而言, 内部名称空间往往意味着内部实现, 例如 task 系统, 其对外 API 均暴露在 `infra` 下,
内部实现位于 `infra::task::` 子命名空间(存放于 `infra/task/impl/` 目录); 内存模块的内部实现位于
`infra::impl::`(存放于 `infra/memory/detail/` 目录); Unicode 重表数据位于 `infra::unicode::impl`
(存放于 `infra/string/impl/tables/` 目录).
如果有更合理的语义也可以不使用 impl 作为目录名, 对外的 API 放在外层目录中, 内部实现放在内部即可.

## 代码风格
优先使用 C++20 之后提供的特性:

- 优先使用 ranges 算法
- 优先使用 指定初始化器(designated initializer)

- 优先使用 `{}`(直接列表初始化) 或者 `= {}`(拷贝列表初始化), 两者同时可以预防窄化转换, 同时后者还可以阻止自动调用 `explicit` 构造函数. 
> [note]: 但是 `= {}` 在配合 `auto` 往往会被推导为 `std::initializer_list`

关于异常和错误码: 
简单来说, 两者的使用取决于该错误的触发频率, 在小于万分之一触发的错误使用 exception, 反之则使用 `std::excepted`.

## 目录
目录统一使用全小写的下划线来命名, 因为有的文件系统是不区别大小写的, 统一使用小写来防止不必要的问题
内部实现的目录永远叫 impl
### src 
src 是源码目录, 其内部分为三个子目录: engine, game, infra.
#### infra
所有引擎功能的基础库, 由于引擎不会对游戏类型做任何意义上的假设, 而 infra 又是默认所有开发者都必须链接的,
所以 infra 中只提供了必要的功能:
- 内存分配器
- 日志系统
- 网络系统
- 跨平台封装的窗口和底层输入事件
- 事件分发器
- 数学库
- RHI 渲染硬件接口
- UTF 编码
- 序列化和反序列化
- 运行时反射
- WebAssembly 运行时与反射桥接(WAMR 宿主 + Zig 脚本工具链, `infra/wasm`)

#### 使用自己的主入口 `MyMain.cpp`
使用者既可以使用自己的主入口, 也可以使用 infra 自带的主入口.
如果要使用自己的主入口, 例如:
假设你现在有自己的主函数 `MyMain.cpp`. 然后通过 
```bash
cmake -S . -B build-xxx \
    -DPICTOR_CUSTOM_MAIN=ON \
    -DPICTOR_MAIN_SOURCE=/path/to/MyMain.cpp \
    -DPICTOR_WITH_ENGINE=ON    # ON=引擎路径, OFF=直接拉 game
cmake --build build-xxx --target Pictor PictorDeploy
```
当 `PICTOR_CUSTOM_MAIN=ON` 时, 其会将 `MyMain.cpp` 编进 Pictor 宿主, 并定义 PICTOR_MAIN_HANDLED, 链接
InfraLauncher 和 InfraDriver. 由于你已经自定义了属于自己的 `MyMain.cpp`, 所以你要手动初始化自己需要的
组件, 或者你可以直接复用 Pictor 自带的初始化流程:
```cpp
int main(int argc, char** argv) {
    // 你的自定义前置逻辑(命令行解析等)...
    int const Exit = infra::RunPictorHost(argc, argv);   // 加载 engine.dll/game.dll -> PictorRootEntry
    // 你的自定义后置逻辑(资源清理等)...
    return Exit;
}
```
或者自定义自己的需要的组件
```cpp
int main(int argc, char** argv) {
    infra::DriverConfig Config;                     // Title / LogFile / WindowWidth / WorkerCount...
    infra::InfraDriver Driver;

    if (!Driver.initializeMemory())                return 1;   // 内存分配器
    if (!Driver.initializeLogger(Config))          return 1;   // 日志系统
    if (!Driver.startWatchdog())                   return 1;   // watchdog
    if (!Driver.initializeTaskPool(Config))        return 1;   // 任务线程池
    if (!Driver.initializePlatform(Config))        return 1;   // 底层 UI(平台窗口/事件)
    if (!Driver.initializeRhi())                   return 1;   // RHI 渲染器

    // 就绪查询: Driver.isMemoryReady() / isLoggerReady() / ... / isBooted()
    // 自定义生命周期: Game.initialize(); ... Driver.pollFrameInput(); ... Game.tick(...);
    // 逆序关闭: Driver.shutdownRhi(); ... Driver.shutdownLogger();(或一次 Driver.shutdown())
    return 0;
}
```

#### 使用 `add_subdirectory(pictor)` 集成
如果你在自己的 CMake 中以库的方式链接了 pictor, 并 `add_executable` 并提供了 main, 此时你需要手动链接
自己需要的目标 (InfraLauncher、InfraDriver、Infra、Mirfak、Caelum ...). 
如果你包含了 `PictorMain.hpp` 则必须先在 TU (翻译单元)中手动定义 `#define PICTOR_MAIN_HANDLED` 否则会
会出现符号缺失.

### intermediate
intermediate 下存放所有中间文件, 包括各种测试的结果, benchmark 的结果和 ai 输出的 reports, 图片等文件.

### mirfak 渲染器
mirfak 渲染器是引擎自带的渲染器


### caelum UI框架
caelum 是定义在 infra 之上的 UI 框架, caelum 和 infra 本身构成一个独立的 UI 框架.