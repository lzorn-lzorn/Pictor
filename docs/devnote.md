
# 命名规范
函数命名, 变量命名, 文件命名要有描述性, 少用缩写. 对于特殊前缀应该提前约定

## 代码命名
### 类型, TypeTrait, Concept
类型, TypeTrait, Concept 表示类型语义使用大驼峰.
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
注意: 不要使用 `_` 结尾, 要使用更具有语义性的命名方案. 例如 类名相对变量名更一般, 而变量名应该更具体, 但是不要用下划线结尾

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

## 目录
目录统一使用全小写的下划线来命名, 因为有的文件系统是不区别大小写的, 统一使用小写来防止不必要的问题
内部实现的目录永远叫 impl
### src 
src 是源码目录, 其内部分为三个子目录: engine, game, infra.
#### infra


### intermediate
intermediate 下存放所有中间文件, 包括个中 benchmark 的结果和 ai 输出的 reports