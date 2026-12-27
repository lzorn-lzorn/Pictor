#pragma once
// Producer.hpp — 生产者: 注册宏 + 条目填充 + TypeMeta 构建 + 注册器。
//
// 三条路径(宏 / 手写 / C++26 反射)最终都落到同一 TypeMeta; 本头提供宏
// 与手写共用的构建代码。注册器在静态初始化期只登记 thunk, 内容填充
// (读取 inline static spec 元组)延迟到 bootstrap/resolve —— 规避 inline
// static 成员间的初始化顺序问题。
//
// 与 serde 的接线: registerType 在 define 之后调用 serde::registerReflectBridge,
// 把每个字段的 toAdt/fromAdt 擦除 thunk 注入 serde 桥表(在定义 TU 内实例化
// 模板, 即"消费者适配器在 define 的 TU 内生成")。reflect 核心头不感知 serde,
// 仅本生产者头包含 SerdeReflect.hpp。

#include <cstdint>
#include <cstdio>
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
 * @brief 空基类哨兵(REFL_TYPE 的默认基类占位)
 */
struct ReflectNullBase {
};

namespace impl {

// ========================= 注册选项 tag(与条目同列表, 任意顺序) =========================
// 选项与条目在 REFL_TYPE 的同一变参列表里混排; 编译期按 IsOption/IsModuleOpt/
// IsBaseOpt/IsAttrsOpt 分类(if constexpr), 预处理器保持哑巴。

/** @brief 模块归属选项(MODULE_NAME("demo")) */
struct ModuleOpt {
    static constexpr bool IsOption = true;
    static constexpr bool IsModuleOpt = true;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = false;
    std::string_view Name;
};

/** @brief 基类选项(BASE(SomeBase)); B 由编译期 FindBase 提取 */
template <typename B>
struct BaseOpt {
    static constexpr bool IsOption = true;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = true;
    static constexpr bool IsAttrsOpt = false;
    using Base = B;
};

/** @brief 类型级属性选项(FN_PARAMS((...))) */
struct AttrsOpt {
    static constexpr bool IsOption = true;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = true;
    AttributeSet Attrs;
};

/** @brief 构造器具名 tag(CTOR_NAME("zero")) */
struct NameTag {
    std::string_view Name;
};

/** @brief 构造器参数类型包 tag(CTOR_PARAMS((float, float, float))) */
template <typename... A>
struct ParamTag {
};

// ========================= 条目工厂(宏展开产物; 重载承载全部形态) =========================

/** @brief 方法条目工厂: 标识符形式(名字已字符串化)与显式名+指针形式共用 */
template <auto FnPtr>
[[nodiscard]] constexpr MethodEntry<FnPtr> makeMethod(std::string_view Name) {
    return MethodEntry<FnPtr>{Name, AttributeSet{}};
}
template <auto FnPtr>
[[nodiscard]] constexpr MethodEntry<FnPtr> makeMethod(std::string_view Name, AttrsOpt Attributes) {
    return MethodEntry<FnPtr>{Name, std::move(Attributes.Attrs)};
}

/** @brief 字段条目工厂(IsBit 区分普通字段/位域) */
template <auto FnPtr>
[[nodiscard]] constexpr FieldEntry<FnPtr> makeField(std::string_view Name, bool IsBit) {
    return FieldEntry<FnPtr>{Name, AttributeSet{}, IsBit};
}
template <auto FnPtr>
[[nodiscard]] constexpr FieldEntry<FnPtr> makeField(std::string_view Name, AttrsOpt Attributes,
                                                    bool IsBit) {
    return FieldEntry<FnPtr>{Name, std::move(Attributes.Attrs), IsBit};
}

/** @brief 构造器条目工厂: 0/1/2 参重载覆盖全部形态(匿名/具名 × 默认/带参) */
template <typename Ty>
[[nodiscard]] constexpr CtorEntry<Ty> makeCtor() {
    return CtorEntry<Ty>{"", AttributeSet{}};
}
template <typename Ty, typename... A>
[[nodiscard]] constexpr CtorEntry<Ty, A...> makeCtor(ParamTag<A...>) {
    return CtorEntry<Ty, A...>{"", AttributeSet{}};
}
template <typename Ty>
[[nodiscard]] constexpr CtorEntry<Ty> makeCtor(NameTag Tag) {
    return CtorEntry<Ty>{Tag.Name, AttributeSet{}};
}
template <typename Ty, typename... A>
[[nodiscard]] constexpr CtorEntry<Ty, A...> makeCtor(ParamTag<A...>, NameTag Tag) {
    return CtorEntry<Ty, A...>{Tag.Name, AttributeSet{}};
}

/** @brief 属性对条目工厂(SetterName 空 = 只读) */
[[nodiscard]] inline PropertyEntry makeProperty(std::string Name, std::string Getter,
                                                std::string Setter) {
    return PropertyEntry{std::move(Name), std::move(Getter), std::move(Setter),
                         AttributeSet{}};
}
[[nodiscard]] inline PropertyEntry makeProperty(std::string Name, std::string Getter,
                                                std::string Setter, AttrsOpt Attributes) {
    return PropertyEntry{std::move(Name), std::move(Getter), std::move(Setter),
                         std::move(Attributes.Attrs)};
}

/** @brief 自由函数条目工厂(模块注册用) */
template <auto FnPtr>
[[nodiscard]] constexpr FunctionEntry<FnPtr> makeFunction(std::string_view Name) {
    return FunctionEntry<FnPtr>{Name, AttributeSet{}};
}
template <auto FnPtr>
[[nodiscard]] constexpr FunctionEntry<FnPtr> makeFunction(std::string_view Name, AttrsOpt Attributes) {
    return FunctionEntry<FnPtr>{Name, std::move(Attributes.Attrs)};
}

// ========================= Lambda 条目(LAMBDA 宏展开产物) =========================

/**
 * @brief lambda 条目: 名字/属性 + 指向静态权威拷贝的指针
 * @note 签名(参数/返回/noexcept/const)不在此 —— 调用期按闭包类型
 *       LambdaSignature<L> 自动萃取; 捕获状态在注册期拷贝进 LambdaReg<L>
 */
template <typename L>
struct LambdaEntry {
    static constexpr bool IsMethod = false;
    static constexpr bool IsField = false;
    static constexpr bool IsCtor = false;
    static constexpr bool IsProperty = false;
    static constexpr bool IsFunction = false;
    static constexpr bool IsLambda = true;
    static constexpr bool IsOption = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = false;
    using Lambda = L;
    std::string_view Name;
    L *Fn;                      // 指向 LambdaReg<L> 的权威拷贝(mutable lambda 可写)
    AttributeSet Attributes;
};

/** @brief lambda 条目工厂: 注册期把捕获状态拷贝进静态存储 */
template <typename L>
[[nodiscard]] LambdaEntry<L> makeLambda(std::string_view Name, const L &Lambda) {
    return LambdaEntry<L>{Name, LambdaReg<L>::ensure(Lambda), AttributeSet{}};
}
template <typename L>
[[nodiscard]] LambdaEntry<L> makeLambda(std::string_view Name, const L &Lambda,
                                        AttrsOpt Attributes) {
    return LambdaEntry<L>{Name, LambdaReg<L>::ensure(Lambda), std::move(Attributes.Attrs)};
}

// ========================= 注册规格折叠(选项 + 条目 → 基类/模块/属性/条目) =========================

/** @brief 编译期从 spec 元组提取基类(BASE 选项; 无则 ReflectNullBase) */
template <typename T, typename = void>
struct BaseOfSpec {
    using Type = ReflectNullBase;
};
template <typename T>
struct BaseOfSpec<T, std::void_t<typename T::Base>> {
    using Type = typename T::Base;
};

template <typename Tuple>
struct FindBase {
    using Type = ReflectNullBase;
};
template <typename T, typename... Rest>
struct FindBase<std::tuple<T, Rest...>> {
    // 经 BaseOfSpec 探测: 条目无 Base 成员时两个分支都合法(conditional_t 不短路)
    using Type = std::conditional_t<T::IsBaseOpt, typename BaseOfSpec<T>::Type,
                                    typename FindBase<std::tuple<Rest...>>::Type>;
};

/** @brief 运行期 fold 提取模块/类型属性选项 */
template <typename El>
void extractOption(const El &Opt, std::string_view &Module, AttributeSet &TypeAttrs) {
    if constexpr (El::IsModuleOpt) {
        Module = Opt.Name;
    } else if constexpr (El::IsAttrsOpt) {
        TypeAttrs = Opt.Attrs;
    }
}

/**
 * @brief spec 折叠结果: 运行期模块/类型属性 + 编译期滤出的纯条目元组(引用)
 */
template <typename EntriesTuple>
struct SpecResult {
    std::string_view Module;
    AttributeSet TypeAttrs;
    EntriesTuple Entries;
};

/** @brief 折叠 spec: 选项 → Module/TypeAttrs; 条目 → 过滤后的引用元组 */
template <typename Tuple>
[[nodiscard]] auto foldSpec(const Tuple &Spec) {
    std::string_view Module{};
    AttributeSet TypeAttrs;
    std::apply([&](const auto &...El) { (extractOption(El, Module, TypeAttrs), ...); }, Spec);
    auto Entries = std::apply(
        [](const auto &...El) {
            return std::tuple_cat([](const auto &E) {
                using D = std::decay_t<decltype(E)>;
                if constexpr (D::IsOption) {
                    return std::tuple<>{};
                } else {
                    return std::tuple<const D &>{E};
                }
            }(El)...);
        },
        Spec);
    return SpecResult<decltype(Entries)>{Module, std::move(TypeAttrs), std::move(Entries)};
}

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

// 默认值属性 → 末参数(DEFAULT_VALUE 挂在方法/构造条目上, 语义上属于最后一个参数)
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
 * @tparam Ty 目标类型
 * @tparam Base 基类(注册期由 BASE 选项提取; 默认无基类)
 * @param Module 注册来源模块(注册期由 MODULE_NAME 选项提取)
 * @return 基础 TypeMeta(成员待 fillEntries 补)
 */
template <typename Ty, typename Base = ReflectNullBase>
[[nodiscard]] TypeMeta buildMetaBase(std::string_view Module = {}) {
    TypeMeta Meta;
    Meta.Id = typeIdOf<Ty>(Module);
    Meta.Name = shortNameOf(Meta.Id.QualifiedName);
    Meta.Namespaces = namespaceListOf(Meta.Id.QualifiedName);
    Meta.Kind = ETypeKind::UserClass;
    Meta.Size = sizeof(Ty);
    Meta.Alignment = alignof(Ty);
    Meta.Traits = computeTraits<Ty>();
    Meta.Ops = makeTypeOps<Ty>();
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
 * @brief 完整注册一个类型: 折叠 spec → 构建 + 填充 + declare + define + serde 桥
 * @tparam Ty 已 REFL_TYPE 的类型
 * @note 手动声明命名空间的运行时交叉校验: 编译器提供内建类型名时,
 *       比对声明限定名与编译器提取的实际作用域 —— 不一致记入
 *       ValidationErrors(bootstrap 报告打印)并立即输出 stderr。运行时校验
 *       对全部 IDE/clangd/IntelliSense 免疫(不是 static_assert, 无编辑器求值)。
 */
template <typename Ty>
void registerType() {
    using Base = typename FindBase<std::decay_t<decltype(Ty::reflect_spec)>>::Type;
    auto Folded = foldSpec(Ty::reflect_spec);
    TypeMeta Meta = buildMetaBase<Ty, Base>(Folded.Module);
    Meta.Attributes = std::move(Folded.TypeAttrs);
#if INFRA_REFLECT_HAS_BUILTIN_TYPENAME
    if (impl::qualifiedNameOf<Ty>() != Meta.Id.QualifiedName) {
        Meta.ValidationErrors.push_back(
            "declared namespace mismatch: declared '" + Meta.Id.QualifiedName +
            "', actual C++ scope '" + std::string{impl::qualifiedNameOf<Ty>()} + "'");
        std::fprintf(stderr,
                     "[reflect] namespace mismatch for '%s': declared '%s', actual '%s'\n",
                     Meta.Name.c_str(), Meta.Id.QualifiedName.c_str(),
                     std::string{impl::qualifiedNameOf<Ty>()}.c_str());
    }
#endif
    std::unordered_map<std::string, size_t> GroupByName;
    std::vector<PendingProperty> Props;
    fillEntries<Ty>(Meta, Folded.Entries, Props, GroupByName);
    resolveProperties(Meta, Props, GroupByName);
    TypeMeta *Shell = TypeRegistry::instance().declare(Meta.Id);
    TypeRegistry::instance().define(Shell, std::move(Meta));
    serde::registerReflectBridge<Ty>(Shell);
}

/**
 * @brief 类注册器(REFL_TYPE 展开产物): 静态初始化期登记 thunk,
 *        内容填充延迟到 bootstrap/resolve(spec 元组已初始化)
 */
template <typename Ty>
struct ReflectRegistrar {
    ReflectRegistrar() {
        TypeRegistry::instance().addPendingRegistrar(+[]() { registerType<Ty>(); },
                                                      Ty::reflect_qualified);
    }
};

/**
 * @brief 枚举注册器(REFL_ENUM 展开产物): 无跨类型依赖, 静态初始化期
 *        直接 declare+define(发布仍由 resolve 统一)
 */
template <typename Enum, typename Underlying>
struct EnumRegistrar {
    EnumRegistrar(std::string_view Qualified, std::string_view Module,
                  AttributeSet TypeAttrs, std::vector<EnumValueMeta> Values) {
        TypeMeta Meta;
        Meta.Id = makeTypeId(Qualified, Module, impl::fnv1aView(Qualified), abiTagOf<Enum>());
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
#if INFRA_REFLECT_HAS_BUILTIN_TYPENAME
        if (impl::qualifiedNameOf<Enum>() != Meta.Id.QualifiedName) {
            Meta.ValidationErrors.push_back(
                "declared namespace mismatch: declared '" + Meta.Id.QualifiedName +
                "', actual C++ scope '" + std::string{impl::qualifiedNameOf<Enum>()} + "'");
        }
#endif
        TypeMeta *Shell = TypeRegistry::instance().declare(Meta.Id);
        TypeRegistry::instance().define(Shell, std::move(Meta));
    }
};

/**
 * @brief 限定名逐层拆分("capella::demo" → {"capella","demo"}; 空串 → 空表)
 */
[[nodiscard]] inline std::vector<std::string> splitQualified(std::string_view Qualified) {
    std::vector<std::string> Out;
    size_t Begin = 0;
    while (Begin <= Qualified.size()) {
        const size_t Pos = Qualified.find("::", Begin);
        if (Pos == std::string_view::npos) {
            if (Begin < Qualified.size())
                Out.emplace_back(Qualified.substr(Begin));
            break;
        }
        Out.emplace_back(Qualified.substr(Begin, Pos - Begin));
        Begin = Pos + 2;
    }
    return Out;
}

/**
 * @brief 自由函数/lambda 条目 → 方法元信息(模块注册共用构建代码)
 * @param Groups 目标重载组表
 * @param EntryValue 条目(FUNCTION / LAMBDA 宏展开产物)
 * @note 宏路径(ModuleRegistrar)与手写路径(makeModuleMeta)共用;
 *       lambda 经 LambdaSignature 自动萃取签名, 调用期回访静态权威拷贝
 */
template <typename Entry>
void fillFunction(std::vector<OverloadGroup> &Groups, const Entry &EntryValue) {
    if constexpr (Entry::IsLambda) {
        using L = typename Entry::Lambda;
        using Traits = typename LambdaSignature<L>::Traits;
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
        Method.Invoke = makeLambdaInvoker<L>();
        (void)mergeIntoGroup(Groups, EntryValue.Name, std::move(Method));
    } else if constexpr (Entry::IsFunction) {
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

/**
 * @brief 模块注册器(REFL_MODULES 展开产物): 静态初始化期直接注册
 * @note Namespace = "pictor::demo" 逐层拆分为 Module.Namespaces
 */
struct ModuleRegistrar {
    template <typename... E>
    ModuleRegistrar(std::string_view Namespace, std::string_view Name, AttributeSet Attributes,
                    E... Entries) {
        ModuleMeta Module;
        Module.Name = std::string{Name};
        Module.Namespaces = splitQualified(Namespace);
        Module.Attributes = std::move(Attributes);
        (fillFunction(Module.Functions, Entries), ...);
        TypeRegistry::instance().registerModule(std::move(Module));
    }
};

} // namespace impl

/**
 * @brief 构建模块元信息(手写注册路径; 与 REFL_MODULES 同一构建代码)
 * @tparam Entries 自由函数/lambda 条目(FUNCTION / LAMBDA 宏展开产物)
 * @param Namespace 模块所在 C++ 命名空间("pictor::demo"; 空 = 全局)
 * @param Name 模块短名
 * @param Attributes 模块级属性
 * @param Entries 条目列表
 * @return 可直接交给 TypeRegistry::registerModule 的模块元信息
 * @note 动态注册场景(条目依赖运行期捕获/局部变量时)使用本函数 +
 *       registerModule; 静态注册场景直接用 REFL_MODULES 宏
 */
template <typename... E>
[[nodiscard]] ModuleMeta makeModuleMeta(std::string_view Namespace, std::string_view Name,
                                        AttributeSet Attributes, E... Entries) {
    ModuleMeta Module;
    Module.Name = std::string{Name};
    Module.Namespaces = impl::splitQualified(Namespace);
    Module.Attributes = std::move(Attributes);
    (impl::fillFunction(Module.Functions, Entries), ...);
    return Module;
}

} // namespace infra

// =============================================================================
//  反射注册宏接口(REFL_*/内部短名)—— 一个概念一个宏 + 选项 tag(任意顺序)
//
//  设计原则:
//    1. 类 / 枚举 / 模块 各只有一个入口宏, 无任何后缀组合(_NS/_MODULE/_FULL 已废除);
//    2. 命名空间固定为第 2 个参数(纯字符串, 必须手动声明 —— 严格可移植,
//       编译期身份依赖该字面量); 其余选项(模块/基类/属性)是类型化 tag,
//       与条目在同一列表里任意混排, 编译期按类型分类;
//    3. 条目统一规则: 标识符形式 1/2 参(名字由 #Fn 自动派生, 拼错 = 编译错误),
//       显式名+指针形式 3 参(重载/改名场景), 属性一律 FN_PARAMS(...);
//    4. 构造器形态由 C++ 工厂重载承载(CTOR_PARAMS/CTOR_NAME tag),
//       不再有 CTOR0/CTOR0_NAMED 之类预处理器局限泄漏。
//
//   类:
//     REFL_TYPE(Vec3, "capella::demo",
//         MODULE_NAME("demo"),                             // 选项: 模块归属
//         BASE(SomeBase),                             // 选项: 基类
//         FN_PARAMS((::infra::attrDoc("Vec3"))),          // 选项: 类型级属性
//         CTOR(CTOR_PARAMS((float, float, float))),
//         CTOR(CTOR_NAME("zero")),
//         FIELD(x),
//         METHOD(add),
//         METHOD(spawn, FN_PARAMS((DEFAULT_VALUE(100)))),
//         METHOD("log",                              // 重载: 显式名+指针(3 参)
//             static_cast<void (reflect_self::*)(const std::string &) const>(
//                 &reflect_self::log),
//             FN_PARAMS((::infra::attrPriority(1)))),
//         PROPERTY(health, getHealth, setHealth))
//
//   枚举(命名空间作用域, Type 写短名):
//     REFL_ENUM(LogLevel, int64_t, "capella::demo", "demo", (),
//         (Debug, 0), (Info, 1), (Warn, 2), (Error, 3))
//
//   模块容器(命名空间作用域, 自由函数挂载):
//     REFL_MODULES(game_math, "capella::game", "game.math", (),
//         FUNCTION(clamp),
//         FUNCTION("lerp2", &game::lerp, FN_PARAMS()))
// =============================================================================

// ── 内部: 预处理器工具 ───────────────────────────────────────────────────────

/**
 * @brief 二级拼接(先展开实参再粘合, 供分派宏按参数个数选择实现)
 */
#define PP_CAT(A, B) PP_CAT_I(A, B)
#define PP_CAT_I(A, B) A##B

/**
 * @brief 变参实参计数(上限 16, 供分派宏选择 _N 实现)
 */
#define PP_NARG(...) PP_NARG_I(__VA_ARGS__, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define PP_NARG_I(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, N, ...) N

/**
 * @brief 逐项映射 F(项), F(项), ...(仅 REFL_ENUM 使用; 项须自含括号保护逗号)
 */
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

/**
 * @brief 解括号(把 (a, b, c) 还原为 a, b, c; 仅供 CTOR_PARAMS 内部使用)
 */
#define PP_UNPAREN(...) __VA_ARGS__

// ── 选项 tag 工厂(REFL_TYPE 列表内使用; 与条目同列表, 任意顺序) ───────────

/**
 * @brief 模块归属选项(所有权标签, 默认 "")
 * @param Name 模块名(自由字符串)
 */
#define MODULE_NAME(Name) ::infra::impl::ModuleOpt{ Name }

/**
 * @brief 基类选项(默认无基类)
 * @param Base 基类类型(如 SomeBase)
 */
#define BASE(Base) ::infra::impl::BaseOpt<Base>{}

/**
 * @brief 类型级/条目级属性选项
 * @param ... 属性列表, 形如 (::infra::attrDoc("..."), ::infra::attrName("..."))
 * @note 空属性写作 FN_PARAMS()
 */
#define FN_PARAMS(...) \
    ::infra::impl::AttrsOpt{ ::infra::AttributeSet{ ::infra::makeAttrs(__VA_ARGS__) } }

/**
 * @brief 构造器参数类型包 tag(CTOR 内使用)
 * @param ... 参数类型包, 形如 (float, float, float)
 */
#define CTOR_PARAMS(...) ::infra::impl::ParamTag<PP_UNPAREN __VA_ARGS__>{}

/**
 * @brief 构造器名字 tag(CTOR 内使用; 匿名构造不写)
 * @param Name 构造器名(字符串, 如 "zero")
 */
#define CTOR_NAME(Name) ::infra::impl::NameTag{ Name }

/**
 * @brief 默认参数值属性(挂在方法条目上, 语义上属于最后一个参数)
 * @param Expr 默认实参表达式文本
 * @note C++ 语言读不到默认实参表达式, 只能以字符串携带; 消费端
 *       (如 WasmHostABI 生成 _default 重载)按参数形状解析该文本
 */
#define DEFAULT_VALUE(Expr) ::infra::Attribute{ "default", std::string{ #Expr } }

// ── 条目宏(统一规则: 标识符形式 1/2 参, 显式名+指针形式 3 参) ─────────────────

/**
 * @brief 方法条目(实例/静态经 FunctionTraits 自动区分)
 * @param Fn 成员标识符(1 参: 名字 = #Fn; 2 参: + FN_PARAMS)
 * @param Name 显式名(3 参形式; 重载/改名场景)
 * @param FnExpr 成员指针表达式(3 参形式, 如 static_cast<...>(&reflect_self::log))
 * @param Attrs 属性(FN_PARAMS(...), 3 参形式必写; 无属性写 FN_PARAMS())
 */
#define METHOD(...) PP_CAT(METHOD_, PP_NARG(__VA_ARGS__))(__VA_ARGS__)
#define METHOD_1(Fn) \
    ::infra::impl::makeMethod<&reflect_self::Fn>(#Fn)
#define METHOD_2(Fn, Attrs) \
    ::infra::impl::makeMethod<&reflect_self::Fn>(#Fn, Attrs)
#define METHOD_3(Name, FnExpr, Attrs) \
    ::infra::impl::makeMethod<FnExpr>(Name, Attrs)

/**
 * @brief 字段条目(1/2/3 参, 规则同 METHOD)
 */
#define FIELD(...) PP_CAT(FIELD_, PP_NARG(__VA_ARGS__))(__VA_ARGS__)
#define FIELD_1(Fn) \
    ::infra::impl::makeField<&reflect_self::Fn>(#Fn, false)
#define FIELD_2(Fn, Attrs) \
    ::infra::impl::makeField<&reflect_self::Fn>(#Fn, Attrs, false)
#define FIELD_3(Name, FnExpr, Attrs) \
    ::infra::impl::makeField<FnExpr>(Name, Attrs, false)

/**
 * @brief 位域字段条目(1/2 参; 无 3 参 —— 位域无重载场景)
 */
#define FIELD_BIT(...) PP_CAT(FIELD_BIT_, PP_NARG(__VA_ARGS__))(__VA_ARGS__)
#define FIELD_BIT_1(Fn) \
    ::infra::impl::makeField<&reflect_self::Fn>(#Fn, true)
#define FIELD_BIT_2(Fn, Attrs) \
    ::infra::impl::makeField<&reflect_self::Fn>(#Fn, Attrs, true)

/**
 * @brief 构造器条目(形态由工厂重载承载, 宏不分派)
 * @note 形态: CTOR()                                    // 匿名默认构造
 *             CTOR(CTOR_PARAMS((float, float)))      // 匿名带参构造
 *             CTOR(CTOR_NAME("zero"))                // 具名默认构造
 *             CTOR(CTOR_PARAMS((float)), CTOR_NAME("s"))  // 具名带参
 */
#define CTOR(...) ::infra::impl::makeCtor<reflect_self>(__VA_ARGS__)

/**
 * @brief 属性对条目(getter/setter 按名解析; 2 参=只读, 3 参=读写, 4 参=带属性)
 * @param Name 属性名(标识符, 自动字符串化)
 * @param GetterName getter 方法名(标识符)
 * @param SetterName setter 方法名(标识符; 省略 = 只读)
 * @param Attrs 属性(FN_PARAMS(...); 只读+属性时 setter 写空位:
 *              PROPERTY(name, getName, , FN_PARAMS((...))))
 */
#define PROPERTY(...) PP_CAT(PROPERTY_, PP_NARG(__VA_ARGS__))(__VA_ARGS__)
#define PROPERTY_2(Name, GetterName) \
    ::infra::impl::makeProperty(#Name, #GetterName, "")
#define PROPERTY_3(Name, GetterName, SetterName) \
    ::infra::impl::makeProperty(#Name, #GetterName, #SetterName)
#define PROPERTY_4(Name, GetterName, SetterName, Attrs) \
    ::infra::impl::makeProperty(#Name, #GetterName, #SetterName, Attrs)

/**
 * @brief 自由函数条目(模块注册用; 1/2/3 参, 规则同 METHOD)
 * @note 跨命名空间函数经 using 引入或退回 3 参形式(全限定指针)
 */
#define FUNCTION(...) PP_CAT(FUNCTION_, PP_NARG(__VA_ARGS__))(__VA_ARGS__)
#define FUNCTION_1(Fn) \
    ::infra::impl::makeFunction<&Fn>(#Fn)
#define FUNCTION_2(Fn, Attrs) \
    ::infra::impl::makeFunction<&Fn>(#Fn, Attrs)
#define FUNCTION_3(Name, FnPtr, Attrs) \
    ::infra::impl::makeFunction<FnPtr>(Name, Attrs)

/**
 * @brief lambda 条目(模块注册用; 2 参 = 名字 + 表达式, 3 参 = + FN_PARAMS 属性)
 * @param Name 导出名(字符串)
 * @param Expr lambda 表达式 —— 签名/参数/返回/noexcept/const/mutable 全部
 *             从闭包类型自动萃取, 无需手写任何签名; 捕获状态在注册期
 *             拷贝进静态存储(要活引用捕获 &/std::ref, 宿主保活)
 * @note 捕获列表含逗号(如 [a, b])时整段表达式加外层括号;
 *       泛型 lambda(模板 operator())不支持, 编译期 static_assert 诊断
 */
#define LAMBDA(...) PP_CAT(LAMBDA_, PP_NARG(__VA_ARGS__))(__VA_ARGS__)
#define LAMBDA_2(Name, Expr) ::infra::impl::makeLambda(Name, Expr)
#define LAMBDA_3(Name, Expr, Attrs) ::infra::impl::makeLambda(Name, Expr, Attrs)

// ── 类注册(唯一入口; 须写于类内) ─────────────────────────────────────────────

/**
 * @brief 命名空间交叉校验(REFL_TYPE 内部使用, 非用户接口)
 * @note 默认走注册期运行时检查(registerType 内, 对所有 IDE/clangd 免疫);
 *       定义 NS_STRICT_CHECK 时额外启用编译期 static_assert(真实
 *       编译器构建/CI 用 —— clangd/VS IntelliSense 求值编译器内建宏会误报)
 */
#if defined(NS_STRICT_CHECK) && !defined(__INTELLISENSE__)                          \
    && INFRA_REFLECT_HAS_BUILTIN_TYPENAME
#define NS_CHECK(Type)                                                     \
    static_assert(::infra::impl::qualifiedNameOf<Type>() == reflect_qualified,            \
                  "REFLECT: 声明的命名空间与 C++ 实际作用域不一致");
#else
#define NS_CHECK(Type)
#endif

/**
 * @brief 类注册: 类型 + 命名空间声明 + 选项/条目(任意顺序)
 * @param Type 本类(短名; 模板类不支持 —— #Type 无法字符串化模板实参)
 * @param Ns 命名空间声明, 形如 "capella::demo"(逐层, 支持任意深度;
 *           嵌套类含外围类名链, 如 "capella::demo::Outer")
 * @param ... 选项(MODULE_NAME/BASE/FN_PARAMS)与条目, 任意混排
 * @note 限定名 = 纯字符串字面量拼接(Ns "::" #Type), 零编译器扩展依赖;
 *       编译期层(typeHashOf/形状键)与运行期层(TypeId)都优先读该声明
 */
#define REFL_TYPE(Type, Ns, ...)                                                       \
    using reflect_self = Type;                                                           \
    static constexpr std::string_view reflect_qualified = Ns "::" #Type;                 \
    NS_CHECK(Type)                                                        \
    inline static const auto reflect_spec = ::std::make_tuple(__VA_ARGS__);              \
    inline static const ::infra::impl::ReflectRegistrar<Type> reflect_registrar{};

// ── 枚举注册(命名空间作用域; Type 写短名) ────────────────────────────────────

/**
 * @brief 枚举注册
 * @param Type 枚举类型(短名, 在所在命名空间内使用)
 * @param Underlying 底层整型(须与枚举声明一致, 如 int64_t)
 * @param Ns 命名空间声明(同 REFL_TYPE)
 * @param Module 注册来源模块
 * @param TypeAttrs 类型级属性, 形如 (::infra::attrDoc("...")) 或 ()
 * @param ... 枚举项列表 (Name, Value), 值为编译期常量表达式
 */
#define REFL_ENUM(Type, Underlying, Ns, Module, TypeAttrs, ...)                        \
    inline static const ::infra::impl::EnumRegistrar<Type, Underlying>                    \
        PP_CAT(GReflectEnumRegistrar_, __COUNTER__){ Ns "::" #Type, Module,               \
            ::infra::AttributeSet{ ::infra::makeAttrs TypeAttrs },                        \
            std::vector<::infra::EnumValueMeta>{                                          \
                PP_MAP(ENUM_VALUE, __VA_ARGS__) } };

/// 枚举项拆包(内部: (Name, Value) → EnumValueMeta)
#define ENUM_VALUE(P) ENUM_VALUE_I P
#define ENUM_VALUE_I(Name, Value) \
    ::infra::EnumValueMeta{#Name, static_cast<int64_t>(Value)}

// ── 模块注册(命名空间作用域; 自由函数挂载容器) ───────────────────────────────

/**
 * @brief 模块注册(自由函数挂载容器)
 * @param Sym 符号名(宏展开产物变量名, 须唯一)
 * @param Ns 模块所在命名空间, 形如 "capella::game"(逐层拆入 ModuleMeta.Namespaces)
 * @param Name 模块名
 * @param TypeAttrs 模块级属性, 形如 (::infra::attrDoc("...")) 或 ()
 * @param ... 自由函数条目(FUNCTION 系列)
 * @note 不同命名空间下的同名模块按限定名共存(注册表按限定键索引)
 */
#define REFL_MODULES(Sym, Ns, Name, TypeAttrs, ...)                                    \
    inline static const ::infra::impl::ModuleRegistrar Sym{ Ns, Name,                    \
        ::infra::AttributeSet{ ::infra::makeAttrs TypeAttrs },                            \
        __VA_ARGS__ };
