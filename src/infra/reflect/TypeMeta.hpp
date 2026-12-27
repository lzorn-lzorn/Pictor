#pragma once
// TypeMeta.hpp — 运行时元对象 Schema(核心 IR)。
//
// TypeMeta 是稳定中间表示: 宏/手写/C++26 反射只是它的生产者, 序列化/
// 脚本绑定/编辑器只是它的消费者, 两者互不感知。本头只做声明; 注册、
// 校验、拓扑在 Registry.hpp。

#include <cstdint>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <infra/reflect/AttributeSet.hpp>
#include <infra/reflect/TypeId.hpp>
#include <infra/reflect/TypeOps.hpp>
#include <infra/reflect/TypeShape.hpp>
#include <infra/reflect/TraitFlags.hpp>

namespace infra {

class ValueBox;
struct ValueRef;
struct TypeMeta;

/**
 * @brief 值存储语义(默认策略结果, 属性可覆盖)
 */
enum class EStorageKind : uint8_t { Value, Borrow, Shared, Unique, Opaque };

/**
 * @brief 借用保活锚(借用者存活期间持有 owner 引用计数)
 */
using Anchor = std::shared_ptr<const void>;

/**
 * @brief 无效成员索引哨兵
 */
inline constexpr size_t GNoIndex = std::numeric_limits<size_t>::max();

/**
 * @brief 类型擦除调用帧(Invoker 的输入/输出通道)
 */
struct CallFrame {
    void *Self = nullptr;                       // 方法 this; 构造调用 = 未构造槽; 静态/自由函数 = nullptr
    std::span<const ValueRef> Args;             // 已解出的实参视图(生命周期覆盖整个调用)
    ValueBox *Result = nullptr;                 // 输出槽(无返回可为 nullptr)
    const void *Aux = nullptr;                  // 消费者私有上下文
    void *Scratch = nullptr;                    // 参数临时区(Invoker 内部转 ScratchFrame)
    Anchor SelfAnchor;                          // self 的保活锚(借用返回时复制给结果)
};

/**
 * @brief 类型擦除调用函数指针(失败抛 infra 异常)
 */
using Invoker = void (*)(CallFrame &);

/**
 * @brief 基类信息(含虚继承调整)
 */
struct BaseMeta {
    TypeId BaseId;                              // 基类身份
    ptrdiff_t Offset = 0;                       // 非虚继承: 派生 → 基 字节偏移
    bool IsVirtual  = false;
    bool IsPublic   = true;
    void *(*AdjustToBase)(void *) = nullptr;    // 虚继承: 偏移不定, 走编译期调整函数
    const TypeMeta *Target = nullptr;           // resolve 期填充(指向注册表)
};

/**
 * @brief 参数元信息
 */
struct ParamMeta {
    std::string Name;                           // 空 = 未命名位置参数
    uint32_t Shape     = GNoShape;              // 完整形状索引(const T& / T* / shared_ptr<T>…)
    TypeId LeafType;                            // 叶子用户类型(无则空)
    EStorageKind Storage = EStorageKind::Value; // 默认策略结果
    bool Nullable  = false;                     // 指针/optional 允许空
    bool HasDefault = false;
    AttributeValue DefaultLiteral;              // resolve 期按形状解析属性文本
    AttributeSet Attributes;
};

/**
 * @brief 方法/自由函数元信息(重载组的一个成员)
 */
struct MethodMeta {
    std::vector<ParamMeta> Params;
    uint32_t ReturnShape = GNoShape;
    TypeId ReturnType;                          // 叶子用户类型(无则空)
    EStorageKind ReturnStorage = EStorageKind::Value;
    bool IsConst   = false;
    bool IsStatic  = false;
    bool IsVirtual = false;                     // 近似: 多态类的成员即视为虚分派候选
    bool IsNoexcept = false;
    bool IsDeleted = false;
    int32_t Priority = 0;                       // 显式分发优先级
    uint32_t MinArity = 0;                      // resolve 期按默认参数计算
    uint32_t MaxArity = 0;
    Invoker Invoke = nullptr;
    AttributeSet Attributes;
};

/**
 * @brief 同名重载组(一组一个分发器)
 */
struct OverloadGroup {
    std::string Name;
    std::vector<MethodMeta> Overloads;
    AttributeSet Attributes;
};

/**
 * @brief 字段访问器(编译期生成; 位域/静态必须走它)
 */
struct FieldAccess {
    void (*Get)(const void *Self, ValueBox &Out) = nullptr;   // 读字段(值拷贝进槽)
    void (*Set)(void *Self, const ValueRef &In) = nullptr;    // 写字段(类型/可写性不满足则抛)
};

/**
 * @brief 字段元信息
 */
struct FieldMeta {
    std::string Name;
    uint32_t Shape  = GNoShape;
    size_t Offset   = 0;                       // 编译期由成员指针算出; 位域无效
    FieldAccess Access;
    bool IsStatic   = false;
    bool IsConst    = false;
    bool IsBitField = false;
    bool IsPublic   = true;
    AttributeSet Attributes;
};

/**
 * @brief 属性(getter/setter 方法对合成; 索引在 TypeMeta.Methods 内)
 */
struct PropertyMeta {
    std::string Name;
    size_t GetterGroup    = GNoIndex;
    size_t GetterOverload = GNoIndex;
    size_t SetterGroup    = GNoIndex;
    size_t SetterOverload = GNoIndex;
    bool HasSetter        = false;
    AttributeSet Attributes;
};

/**
 * @brief 构造器元信息
 */
struct ConstructorMeta {
    std::string Name;                          // "" 默认构造 / "fromXYZ" 命名构造
    std::vector<ParamMeta> Params;
    bool IsExplicit = false;
    bool IsNoexcept = false;
    bool IsDeleted  = false;
    Invoker Invoke  = nullptr;                 // Self 指向未构造内存
    AttributeSet Attributes;
};

/**
 * @brief 枚举项元信息
 */
struct EnumValueMeta {
    std::string Name;
    int64_t Value = 0;
    AttributeSet Attributes;
};

/**
 * @brief 模块元信息(自由函数/类型挂载容器)
 * @note Namespaces: 模块所在 C++ 命名空间(逐层保存, 与 TypeMeta.Namespaces 同约定)。
 *       不同命名空间下的同名模块经限定名区分, 语义与 C++ namespace 一致。
 */
struct ModuleMeta {
    std::string Name;
    std::vector<std::string> Namespaces;   // 所在命名空间逐层段(空 = 全局作用域/未指定)
    std::vector<TypeId> Types;
    std::vector<OverloadGroup> Functions;
    std::vector<std::string> SubModules;
    std::vector<std::string> DependsOn;
    AttributeSet Attributes;
};

/**
 * @brief 类型主描述(运行时元对象)
 */
struct TypeMeta {
    TypeId Id;
    std::string Name;                          // 短名 "Vec3"
    std::vector<std::string> Namespaces;
    ETypeKind Kind = ETypeKind::UserClass;     // UserClass / Enum

    // ── 布局与生命周期 ──
    size_t Size      = 0;
    size_t Alignment = 1;
    ETraitFlag Traits = ETraitFlag::None;
    uint32_t SelfShape = GNoShape;             // 本类型自身的驻留形状索引

    // ── 关系 ──
    std::vector<BaseMeta> Bases;
    std::vector<ConstructorMeta> Constructors;
    std::vector<OverloadGroup> Methods;
    std::vector<FieldMeta> Fields;
    std::vector<PropertyMeta> Properties;
    std::vector<EnumValueMeta> Enumerators;
    std::vector<TypeId> NestedTypes;

    // ── 操作与注解 ──
    TypeOps Ops;
    AttributeSet Attributes;
    std::vector<uint32_t> Dependencies;        // 签名/字段/基类引用的形状索引(去重)

    // ── 注册簿记(消费者不可修改) ──
    uint32_t DeclaredAt = 0;
    bool IsFullyDefined = false;               // define 完成、可安全读取
    bool IsValidated    = false;
    std::vector<std::string> ValidationErrors;
};

} // namespace infra
