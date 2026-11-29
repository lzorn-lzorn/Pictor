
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
注意: 不要使用 `_` 结尾, 要使用更具有语义性的命名方案. 例如 类名相对变量名更一般, 而变量名应该更具体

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

### 函数, 成员函数, lambda
函数, 成员函数, lambda 使用小驼峰且动词, 介词, 动词短语开头, 表示动作.
常见的情况:
- 表示获取语义可以使用 get 开头
- 表示执行语义使用 do 开头, 例如返回 `void` 或者 C 风格将返回值存入参数中的情况
- 表示谓词使用一般疑问词开头, 例如返回 `bool`, 或是 `std::optional` 的函数, 不完全如此, 主要参考语义
- 表示转换语义可以使用 as 开头
api 完整注释格式:
```
/**
 * @brief API 行为
 * @tparam 类型约束的输入
 *      \tparam1 类型参数1 含义;
 * @param 参数含义和有效输入范围
 *      \param1 参数1 含义; 有效输入范围
 *      \param2 参数2 含义; 有效输入范围
 *      ...
 * @return 返回值含义和有效返回范围
 * @note 注意事项
 */
```
非完整格式(并非每一个 api 都需要严格注释可以有以下简化)
```cpp
// @brief API 行为
```
或者
```cpp
// @note API 行为
```

### 命名空间
命名空间 (namespace) 应该使用 **一个小写单词** 表示. 虽然你不需要吝啬命名空间的使用, 但
也应该确实其含义以免多级命名空间过长的情况, 大致控制在三级(不用非要用满三级):

**主名称空间::系统名称空间::内部模块名称空间**
## 目录
目录统一使用全小写的下划线来命名, 因为有的文件系统是不区别大小写的, 统一使用小写来防止不必
要的问题

infra 与其余目录统一基于 C++23 开发, 不做旧标准兼容: 直接使用原生
`[[nodiscard]]` / `[[likely]]` 等属性与 `std::optional` / `std::expected` /
`std::variant` / `std::string_view` 等标准库设施, 不使用兼容宏或垫片。
(唯一例外: <infra/functions/Optional.hpp> 作为自包含的独立工具保留,
infra 其余代码不引用它。)