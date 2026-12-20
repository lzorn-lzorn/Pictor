#pragma once
// Producer.hpp — 生产者: 注册宏 + 条目填充 + TypeMeta 构建 + 注册器。
//
// 三条路径(宏 / 手写 / C++26 反射)最终都落到同一 TypeMeta; 本头提供宏
// 与手写共用的构建代码。注册器在静态初始化期只登记 thunk, 内容填充
// (读取 inline static 条目元组)延迟到 bootstrap/resolve —— 规避 inline
// static 成员间的初始化顺序问题。
//
// 与 serde 的接线: registerType 在 define 之后调用 serde::registerReflectBridge,
// 把每个字段的 toAdt/fromAdt 擦除 thunk 注入 serde 桥表(在定义 TU 内实例化
// 模板, 即"消费者适配器在 define 的 TU 内生成")。reflect 核心头不感知 serde,
// 仅本生产者头包含 SerdeReflect.hpp。

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <infra/reflect/AttributeSet.hpp>
#include <infra/reflect/Entry.hpp>
#include <infra/reflect/Invoker.hpp>
#include <infra/reflect/Registry.hpp>
#include <infra/reflect/TypeMeta.hpp>
#include <infra/serde/SerdeReflect.hpp>

namespace infra {

/**
 * @brief 空基类哨兵(REFLECT_EXPORT 的无基类占位)
 */
struct ReflectNullBase {
};

namespace impl {

template <typename Ty, typename = void>
struct BaseOf {
    using Type = ReflectNullBase;
};

template <typename Ty>
struct BaseOf<Ty, std::void_t<typename Ty::reflect_base>> {
    using Type = typename Ty::reflect_base;
};

// 静态上转型检测(替代已被 C++26 移除的 std::is_virtual_base_of):
// D* → B* 的 static_cast 仅在"非虚且无歧义基类"时合法; 经重载决议探测,
// 合法 → 非虚基; 非法(虚基/非基类) → 视为虚基路径(走调整函数)。
template <typename B, typename D>
auto CanStaticUpcastImpl(int)
    -> decltype(static_cast<B *>(static_cast<D *>(nullptr)), std::true_type{});
template <typename B, typename D>
auto CanStaticUpcastImpl(...) -> std::false_type;

template <typename D, typename B>
inline constexpr bool CanStaticUpcast = decltype(CanStaticUpcastImpl<B, D>(0))::value;

// 待解析的 getter/setter 属性(方法组建完后按名解析成索引)
struct PendingProperty {
    std::string Name;
    std::string GetterName;
    std::string SetterName;
    AttributeSet Attributes;
};

// 默认值属性 → 末参数(REFLECT_DEFAULT 挂在方法/构造条目上, 语义上属于最后一个参数)
inline void applyDefaultAttribute(ParamMeta &Param, const AttributeSet &Attrs) {
    if (const auto Text = Attrs.get<std::string>("default")) {
        Param.HasDefault = true;
        Param.Attributes.add(Attribute{"default", *Text});
    }
}

template <typename Ty, typename Tuple>
struct CtorInvokerOf;

template <typename Ty, typename... A>
struct CtorInvokerOf<Ty, std::tuple<A...>> {
    static Invoker make() {
        return makeCtorInvoker<Ty, A...>();
    }
};

/**
 * @brief 构建类型的基础元信息(名字/布局/特征/ops/基类)
 * @tparam Ty 目标类型(REFLECT_EXPORT 或手写路径; 缺省成员按空处理)
 * @return 基础 TypeMeta(成员待 fillEntries 补)
 */
template <typename Ty>
[[nodiscard]] TypeMeta buildMetaBase() {
    TypeMeta Meta;
    Meta.Id = typeIdOf<Ty>(ModuleOf<Ty>::Value);
    Meta.Name = shortNameOf(Meta.Id.QualifiedName);
    Meta.Namespaces = namespaceListOf(Meta.Id.QualifiedName);
    Meta.Kind = ETypeKind::UserClass;
    Meta.Size = sizeof(Ty);
    Meta.Alignment = alignof(Ty);
    Meta.Traits = computeTraits<Ty>();
    Meta.Ops = makeTypeOps<Ty>();
    using Base = typename BaseOf<Ty>::Type;
    if constexpr (!std::is_same_v<Base, ReflectNullBase>) {
        BaseMeta BaseSlot;
        BaseSlot.BaseId = typeIdOf<Base>(ModuleOf<Base>::Value);
        BaseSlot.IsPublic = true;
        BaseSlot.IsVirtual = !CanStaticUpcast<Ty, Base>;
        if constexpr (CanStaticUpcast<Ty, Base>) {
            BaseSlot.Offset = baseOffsetOf<Ty, Base>();
        } else {
            BaseSlot.Offset = 0;
            BaseSlot.AdjustToBase = makeBaseAdjuster<Ty, Base>();
        }
        Meta.Bases.push_back(std::move(BaseSlot));
    }
    Meta.Attributes = TypeAttrsOf<Ty>::value();
    Meta.SelfShape = TypeRegistry::instance().internShape(GShapeNodeOf<Ty>);
    return Meta;
}

template <typename Ty, typename Entry>
void fillOne(TypeMeta &Meta, const Entry &EntryValue, std::vector<PendingProperty> &Props,
             std::unordered_map<std::string, size_t> &GroupByName) {
    if constexpr (Entry::IsMethod) {
        using Traits = FunctionTraits<std::remove_cv_t<decltype(Entry::Fn)>>;
        using Return = typename Traits::Return;
        constexpr auto FnValue = Entry::Fn;
        MethodMeta Method;
        Method.Params = buildParamsFromTuple<typename Traits::Arguments>();
        Method.ReturnShape = TypeRegistry::instance().internShape(GShapeNodeOf<Return>);
        Method.ReturnType = LeafTypeIdOf<Return>::make();
        Method.ReturnStorage = defaultStorageOf<Return>();
        Method.IsConst = Traits::IsConst;
        Method.IsStatic = !Traits::IsMemberFunction;
        Method.IsVirtual = Traits::IsMemberFunction &&
                           hasTrait(computeTraits<Ty>(), ETraitFlag::Polymorphic);
        Method.IsNoexcept = Traits::IsNoexcept;
        Method.Priority = static_cast<int32_t>(
            EntryValue.Attributes.template get<int64_t>("priority").value_or(0));
        Method.Attributes = EntryValue.Attributes;
        if (!Method.Params.empty()) {
            applyDefaultAttribute(Method.Params.back(), EntryValue.Attributes);
        }
        Method.Invoke = makeMethodInvoker<Ty, FnValue>();
        const size_t Index = mergeIntoGroup(Meta.Methods, EntryValue.Name, std::move(Method));
        GroupByName[std::string{EntryValue.Name}] = Index;
    } else if constexpr (Entry::IsField) {
        using Field = std::remove_cvref_t<decltype(std::declval<Ty &>() .* Entry::Fn)>;
        constexpr auto FnValue = Entry::Fn;
        FieldMeta FieldSlot;
        FieldSlot.Name = std::string{EntryValue.Name};
        FieldSlot.Shape = TypeRegistry::instance().internShape(GShapeNodeOf<Field>);
        FieldSlot.Offset = EntryValue.IsBitField ? 0 : offsetOfMember<Ty, FnValue>();
        FieldSlot.Access = makeFieldAccess<Ty, FnValue>();
        FieldSlot.IsConst = EntryValue.IsBitField
                                ? false
                                : std::is_const_v<std::remove_reference_t<
                                      decltype(std::declval<Ty &>() .* Entry::Fn)>>;
        FieldSlot.IsBitField = EntryValue.IsBitField;
        FieldSlot.Attributes = EntryValue.Attributes;
        Meta.Fields.push_back(std::move(FieldSlot));
    } else if constexpr (Entry::IsCtor) {
        ConstructorMeta Ctor;
        Ctor.Name = std::string{EntryValue.Name};
        Ctor.Params = buildParamsFromTuple<typename Entry::Arguments>();
        if (!Ctor.Params.empty()) {
            applyDefaultAttribute(Ctor.Params.back(), EntryValue.Attributes);
        }
        Ctor.Invoke = CtorInvokerOf<Ty, typename Entry::Arguments>::make();
        Ctor.Attributes = EntryValue.Attributes;
        Meta.Constructors.push_back(std::move(Ctor));
    } else if constexpr (Entry::IsProperty) {
        Props.push_back(PendingProperty{std::string{EntryValue.Name}, EntryValue.GetterName,
                                        EntryValue.SetterName, EntryValue.Attributes});
    }
}

template <typename Ty, typename Tuple, size_t... I>
void fillEntriesImpl(TypeMeta &Meta, const Tuple &Entries, std::vector<PendingProperty> &Props,
                     std::unordered_map<std::string, size_t> &GroupByName,
                     std::index_sequence<I...>) {
    (fillOne<Ty>(Meta, std::get<I>(Entries), Props, GroupByName), ...);
}

/**
 * @brief 按条目元组填充成员(编译期展开, 运行期写 TypeMeta)
 */
template <typename Ty, typename Tuple>
void fillEntries(TypeMeta &Meta, const Tuple &Entries, std::vector<PendingProperty> &Props,
                 std::unordered_map<std::string, size_t> &GroupByName) {
    fillEntriesImpl<Ty>(Meta, Entries, Props, GroupByName,
                        std::make_index_sequence<std::tuple_size_v<Tuple>>());
}

/**
 * @brief 属性解析: getter/setter 名字 → 方法组索引(取组内首个重载)
 */
inline void resolveProperties(TypeMeta &Meta, const std::vector<PendingProperty> &Props,
                              const std::unordered_map<std::string, size_t> &GroupByName) {
    for (const PendingProperty &Prop : Props) {
        PropertyMeta Property;
        Property.Name = Prop.Name;
        Property.Attributes = Prop.Attributes;
        if (const auto It = GroupByName.find(Prop.GetterName); It != GroupByName.end()) {
            Property.GetterGroup = It->second;
            Property.GetterOverload = 0;
            if (Meta.Methods[It->second].Overloads.size() > 1) {
                Meta.ValidationErrors.push_back(
                    "property getter has overloads (using first): " + Prop.GetterName);
            }
        } else {
            Meta.ValidationErrors.push_back("property getter not found: " + Prop.GetterName);
        }
        if (!Prop.SetterName.empty()) {
            if (const auto It = GroupByName.find(Prop.SetterName); It != GroupByName.end()) {
                Property.SetterGroup = It->second;
                Property.SetterOverload = 0;
                Property.HasSetter = true;
            } else {
                Meta.ValidationErrors.push_back("property setter not found: " + Prop.SetterName);
            }
        }
        Meta.Properties.push_back(std::move(Property));
    }
}

/**
 * @brief 完整注册一个类型: 构建 + 填充 + declare + define + serde 桥
 * @tparam Ty 已 REFLECT_EXPORT 的类型
 */
template <typename Ty>
void registerType() {
    TypeMeta Meta = buildMetaBase<Ty>();
    std::unordered_map<std::string, size_t> GroupByName;
    std::vector<PendingProperty> Props;
    fillEntries<Ty>(Meta, Ty::reflect_entries, Props, GroupByName);
    resolveProperties(Meta, Props, GroupByName);
    TypeMeta *Shell = TypeRegistry::instance().declare(Meta.Id);
    TypeRegistry::instance().define(Shell, std::move(Meta));
    serde::registerReflectBridge<Ty>(Shell);
}

/**
 * @brief 类注册器(REFLECT_EXPORT 展开产物): 静态初始化期登记 thunk,
 *        内容填充延迟到 bootstrap/resolve(条目元组已初始化)
 */
template <typename Ty>
struct ReflectRegistrar {
    ReflectRegistrar() {
        TypeRegistry::instance().addPendingRegistrar(+[]() { registerType<Ty>(); },
                                                     Ty::reflect_qualified);
    }
};

/**
 * @brief 枚举注册器(REFLECT_ENUM 展开产物): 无跨类型依赖, 静态初始化期
 *        直接 declare+define(发布仍由 resolve 统一)
 */
template <typename Enum, typename Underlying>
struct EnumRegistrar {
    EnumRegistrar(std::string_view Module, AttributeSet TypeAttrs,
                  std::vector<EnumValueMeta> Values) {
        TypeMeta Meta;
        Meta.Id = typeIdOf<Enum>(Module);
        Meta.Name = shortNameOf(Meta.Id.QualifiedName);
        Meta.Namespaces = namespaceListOf(Meta.Id.QualifiedName);
        Meta.Kind = ETypeKind::Enum;
        Meta.Size = sizeof(Enum);
        Meta.Alignment = alignof(Enum);
        Meta.Traits = computeTraits<Enum>();
        Meta.Ops = makeTypeOps<Enum>();
        Meta.Enumerators = std::move(Values);
        Meta.Attributes = std::move(TypeAttrs);
        Meta.SelfShape = TypeRegistry::instance().internShape(GShapeNodeOf<Enum>);
        TypeMeta *Shell = TypeRegistry::instance().declare(Meta.Id);
        TypeRegistry::instance().define(Shell, std::move(Meta));
    }
};

/**
 * @brief 模块注册器(REFLECT_MODULE 展开产物): 静态初始化期直接注册
 */
struct ModuleRegistrar {
    template <typename... E>
    ModuleRegistrar(std::string_view Name, AttributeSet Attrs, E... Entries) {
        ModuleMeta Module;
        Module.Name = std::string{Name};
        Module.Attributes = std::move(Attrs);
        (fillFunction(Module.Functions, Entries), ...);
        TypeRegistry::instance().registerModule(std::move(Module));
    }

private:
    template <typename Entry>
    static void fillFunction(std::vector<OverloadGroup> &Groups, const Entry &EntryValue) {
        if constexpr (Entry::IsFunction) {
            using Traits = FunctionTraits<std::remove_cv_t<decltype(Entry::Fn)>>;
            using Return = typename Traits::Return;
            MethodMeta Method;
            Method.Params = buildParamsFromTuple<typename Traits::Arguments>();
            Method.ReturnShape = TypeRegistry::instance().internShape(GShapeNodeOf<Return>);
            Method.ReturnType = LeafTypeIdOf<Return>::make();
            Method.ReturnStorage = defaultStorageOf<Return>();
            Method.IsStatic = true;
            Method.IsNoexcept = Traits::IsNoexcept;
            Method.Priority = static_cast<int32_t>(
                EntryValue.Attributes.template get<int64_t>("priority").value_or(0));
            Method.Attributes = EntryValue.Attributes;
            if (!Method.Params.empty()) {
                applyDefaultAttribute(Method.Params.back(), EntryValue.Attributes);
            }
            constexpr auto FnValue = Entry::Fn;
            Method.Invoke = makeFreeFunctionInvoker<FnValue>();
            (void)mergeIntoGroup(Groups, EntryValue.Name, std::move(Method));
        }
    }
};

} // namespace impl

} // namespace infra

// ========================= 预处理器工具(沿用工程既有 PP 设施) =========================
#define PP_CAT(A, B) PP_CAT_I(A, B)
#define PP_CAT_I(A, B) A##B

#define PP_NARG(...) PP_NARG_I(__VA_ARGS__, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define PP_NARG_I(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, N, ...) N

#define PP_FOR_EACH(F, ...) PP_CAT(PP_FOR_EACH_, PP_NARG(__VA_ARGS__))(F, __VA_ARGS__)
#define PP_FOR_EACH_1(F, A) F(A)
#define PP_FOR_EACH_2(F, A, B) F(A) F(B)
#define PP_FOR_EACH_3(F, A, B, C) F(A) F(B) F(C)
#define PP_FOR_EACH_4(F, A, B, C, D) F(A) F(B) F(C) F(D)
#define PP_FOR_EACH_5(F, A, B, C, D, E) F(A) F(B) F(C) F(D) F(E)
#define PP_FOR_EACH_6(F, A, B, C, D, E, G) F(A) F(B) F(C) F(D) F(E) F(G)
#define PP_FOR_EACH_7(F, A, B, C, D, E, G, H) F(A) F(B) F(C) F(D) F(E) F(G) F(H)
#define PP_FOR_EACH_8(F, A, B, C, D, E, G, H, I) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I)
#define PP_FOR_EACH_9(F, A, B, C, D, E, G, H, I, J) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J)
#define PP_FOR_EACH_10(F, A, B, C, D, E, G, H, I, J, K) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J) F(K)
#define PP_FOR_EACH_11(F, A, B, C, D, E, G, H, I, J, K, L) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J) F(K) F(L)
#define PP_FOR_EACH_12(F, A, B, C, D, E, G, H, I, J, K, L, M) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J) F(K) F(L) F(M)
#define PP_FOR_EACH_13(F, A, B, C, D, E, G, H, I, J, K, L, M, N) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J) F(K) F(L) F(M) F(N)
#define PP_FOR_EACH_14(F, A, B, C, D, E, G, H, I, J, K, L, M, N, O) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J) F(K) F(L) F(M) F(N) F(O)
#define PP_FOR_EACH_15(F, A, B, C, D, E, G, H, I, J, K, L, M, N, O, P) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J) F(K) F(L) F(M) F(N) F(O) F(P)
#define PP_FOR_EACH_16(F, A, B, C, D, E, G, H, I, J, K, L, M, N, O, P, Q) F(A) F(B) F(C) F(D) F(E) F(G) F(H) F(I) F(J) F(K) F(L) F(M) F(N) F(O) F(P) F(Q)

#define PP_MAP(F, ...) PP_CAT(PP_MAP_, PP_NARG(__VA_ARGS__))(F, __VA_ARGS__)
#define PP_MAP_1(F, A) F(A)
#define PP_MAP_2(F, A, B) F(A), F(B)
#define PP_MAP_3(F, A, B, C) F(A), F(B), F(C)
#define PP_MAP_4(F, A, B, C, D) F(A), F(B), F(C), F(D)
#define PP_MAP_5(F, A, B, C, D, E) F(A), F(B), F(C), F(D), F(E)
#define PP_MAP_6(F, A, B, C, D, E, G) F(A), F(B), F(C), F(D), F(E), F(G)
#define PP_MAP_7(F, A, B, C, D, E, G, H) F(A), F(B), F(C), F(D), F(E), F(G), F(H)
#define PP_MAP_8(F, A, B, C, D, E, G, H, I) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I)
#define PP_MAP_9(F, A, B, C, D, E, G, H, I, J) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J)
#define PP_MAP_10(F, A, B, C, D, E, G, H, I, J, K) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J), F(K)
#define PP_MAP_11(F, A, B, C, D, E, G, H, I, J, K, L) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J), F(K), F(L)
#define PP_MAP_12(F, A, B, C, D, E, G, H, I, J, K, L, M) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J), F(K), F(L), F(M)
#define PP_MAP_13(F, A, B, C, D, E, G, H, I, J, K, L, M, N) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J), F(K), F(L), F(M), F(N)
#define PP_MAP_14(F, A, B, C, D, E, G, H, I, J, K, L, M, N, O) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J), F(K), F(L), F(M), F(N), F(O)
#define PP_MAP_15(F, A, B, C, D, E, G, H, I, J, K, L, M, N, O, P) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J), F(K), F(L), F(M), F(N), F(O), F(P)
#define PP_MAP_16(F, A, B, C, D, E, G, H, I, J, K, L, M, N, O, P, Q) F(A), F(B), F(C), F(D), F(E), F(G), F(H), F(I), F(J), F(K), F(L), F(M), F(N), F(O), F(P), F(Q)

#define PP_UNPAREN(...) __VA_ARGS__

// ========================= 属性宏 =========================

/**
 * @brief 默认值属性(宏字符串化: 语言读不到默认实参表达式, 只能带文本)
 * @note resolve 期按参数形状解析文本为带类型字面量
 */
#define REFLECT_DEFAULT(Expr) ::infra::Attribute{ "default", std::string{ #Expr } }

// ========================= 条目宏(每条目外层需括号) =========================
// @notice 名字参数直接透传字符串字面量(不做 # 字符串化, 避免双重引号)

#define REFLECT_METHOD(Name, MemPtr, Attrs) \
    ::infra::MethodEntry<MemPtr>{Name, ::infra::AttributeSet{::infra::makeAttrs Attrs}}

#define REFLECT_FIELD(Name, MemPtr, Attrs) \
    ::infra::FieldEntry<MemPtr>{Name, ::infra::AttributeSet{::infra::makeAttrs Attrs}, false}

#define REFLECT_FIELD_BIT(Name, MemPtr, Attrs) \
    ::infra::FieldEntry<MemPtr>{Name, ::infra::AttributeSet{::infra::makeAttrs Attrs}, true}

#define REFLECT_CTOR(ParamTypes, CtorName, Attrs) \
    ::infra::CtorEntry<reflect_self, PP_UNPAREN ParamTypes>{CtorName, \
        ::infra::AttributeSet{::infra::makeAttrs Attrs}}

#define REFLECT_PROPERTY(Name, GetterName, SetterName, Attrs) \
    ::infra::PropertyEntry{Name, GetterName, SetterName, \
        ::infra::AttributeSet{::infra::makeAttrs Attrs}}

#define REFLECT_FUNCTION(Name, FnPtr, Attrs) \
    ::infra::FunctionEntry<FnPtr>{Name, ::infra::AttributeSet{::infra::makeAttrs Attrs}}

// ========================= 类 =========================

#define REFLECT_MEMBER_ITEM(P) REFLECT_MEMBER_ITEM_I P
#define REFLECT_MEMBER_ITEM_I(...) __VA_ARGS__

#define REFLECT_MODULE_ITEM(P) REFLECT_MODULE_ITEM_I P
#define REFLECT_MODULE_ITEM_I(...) __VA_ARGS__

#define REFLECT_ENUM_VALUE(P) REFLECT_ENUM_VALUE_I P
#define REFLECT_ENUM_VALUE_I(Name, Value) \
    ::infra::EnumValueMeta{#Name, static_cast<int64_t>(Value)}

/**
 * @brief 类元信息 + 注册器(须写于类内, 先于 REFLECT_MEMBERS)
 * @param Type 本类
 * @param Base 基类(无基类写 ::infra::ReflectNullBase)
 * @param Module 注册来源模块
 * @param TypeAttrs 类型级属性, 形如 (::infra::attrName("Vec"))
 * @note 依赖 MSVC /Zc:preprocessor(工程已全局启用)
 */
#define REFLECT_EXPORT(Type, Base, Module, TypeAttrs)                                    \
    using reflect_self = Type;                                                           \
    using reflect_base = Base;                                                           \
    static constexpr std::string_view reflect_qualified =                                \
        ::infra::impl::qualifiedNameOf<Type>();                                          \
    static constexpr std::string_view reflect_module = Module;                           \
    inline static const ::infra::AttributeSet reflect_type_attrs =                       \
        ::infra::AttributeSet{::infra::makeAttrs TypeAttrs};                             \
    inline static const ::infra::impl::ReflectRegistrar<Type> reflect_registrar{};

/**
 * @brief 成员列表(须写于类内, 后于 REFLECT_EXPORT; 每条目外层需括号)
 */
#define REFLECT_MEMBERS(...)                                                             \
    inline static const auto reflect_entries =                                           \
        ::std::make_tuple(__VA_OPT__(PP_MAP(REFLECT_MEMBER_ITEM, __VA_ARGS__)));

// ========================= 枚举(命名空间作用域) =========================

/**
 * @brief 枚举注册: REFLECT_ENUM(EKind, int32_t, "test", (), (A, 0), (B, 1))
 * @note 值为编译期常量表达式(字面量或全限定枚举项)
 */
#define REFLECT_ENUM(Type, Underlying, Module, TypeAttrs, ...)                           \
    inline static const ::infra::impl::EnumRegistrar<Type, Underlying>                   \
        PP_CAT(GReflectEnumRegistrar_, __COUNTER__){ Module,                             \
            ::infra::AttributeSet{::infra::makeAttrs TypeAttrs},                         \
            std::vector<::infra::EnumValueMeta>{                                         \
                PP_MAP(REFLECT_ENUM_VALUE, __VA_ARGS__)} };

// ========================= 模块(命名空间作用域) =========================

/**
 * @brief 模块注册: REFLECT_MODULE(mygame_math, "mygame.math", (),
 *         (REFLECT_FUNCTION("clamp", &mygame::clamp, ())))
 */
#define REFLECT_MODULE(Sym, Name, TypeAttrs, ...)                                        \
    inline static const ::infra::impl::ModuleRegistrar Sym{ Name,                        \
        ::infra::AttributeSet{::infra::makeAttrs TypeAttrs},                             \
        __VA_OPT__(PP_MAP(REFLECT_MODULE_ITEM, __VA_ARGS__)) };
