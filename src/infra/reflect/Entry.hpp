#pragma once
// Entry.hpp — 注册条目描述符 + 函数签名萃取 + 参数元信息构建。
//
// METHOD/FIELD/CTOR/... 宏展开为条目对象(编译期携带成员指针/
// 类型, 运行期携带名字/属性); fillEntries 按条目类型(if constexpr)分派
// 填充 TypeMeta。FunctionTraits 覆盖成员函数指针的全部限定形态
// (const / & / && / noexcept)与自由函数指针。

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <infra/reflect/AttributeSet.hpp>
#include <infra/reflect/Registry.hpp>
#include <infra/reflect/TypeMeta.hpp>

namespace infra {

namespace impl {

// ========================= 函数签名萃取 =========================

template <typename Ty>
struct FunctionTraits;

// 自由函数指针
template <typename R, typename... A>
struct FunctionTraits<R (*)(A...)> {
    using Class     = void;
    using Return    = R;
    using Arguments = std::tuple<A...>;
    static constexpr bool IsMemberFunction = false;
    static constexpr bool IsConst          = false;
    static constexpr bool IsNoexcept       = false;
    static constexpr bool IsLValueRef      = false;
    static constexpr bool IsRValueRef      = false;
};

template <typename R, typename... A>
struct FunctionTraits<R (*)(A...) noexcept> : FunctionTraits<R (*)(A...)> {
    static constexpr bool IsNoexcept = true;
};

// 成员函数指针(含全部 cv/ref/noexcept 限定形态)
template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...)> {
    using Class     = C;
    using Return    = R;
    using Arguments = std::tuple<A...>;
    static constexpr bool IsMemberFunction = true;
    static constexpr bool IsConst          = false;
    static constexpr bool IsNoexcept       = false;
    static constexpr bool IsLValueRef      = false;
    static constexpr bool IsRValueRef      = false;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) const> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsConst = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) &> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsLValueRef = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) const &> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsLValueRef = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) &&> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsRValueRef = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) const &&> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsRValueRef = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) noexcept> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsNoexcept = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) const noexcept> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsConst    = true;
    static constexpr bool IsNoexcept = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) & noexcept> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsLValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) const & noexcept> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsLValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) && noexcept> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsRValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

template <typename R, typename C, typename... A>
struct FunctionTraits<R (C::*)(A...) const && noexcept> : FunctionTraits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsRValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

// ========================= 静态成员检测 =========================

/**
 * @brief 类型所属模块(注册宏未提供时为空; 叶子类型依赖边用它取默认模块)
 * @note 模块归属由注册选项(MODULE_NAME tag)在注册期提供, 非类成员
 */
template <typename Ty, typename = void>
struct ModuleOf {
    static constexpr std::string_view Value = {};
};

// ========================= 默认存储/可空判定 =========================

template <typename A>
[[nodiscard]] constexpr EStorageKind defaultStorageOf() noexcept {
    if constexpr (std::is_reference_v<A>) {
        return EStorageKind::Borrow;
    } else if constexpr (std::is_pointer_v<A>) {
        return EStorageKind::Borrow;
    } else if constexpr (IsSharedPtr<std::remove_cv_t<A>>::value) {
        return EStorageKind::Shared;
    } else if constexpr (IsUniquePtr<std::remove_cv_t<A>>::value) {
        return EStorageKind::Unique;
    } else {
        return EStorageKind::Value;
    }
}

template <typename A>
[[nodiscard]] constexpr bool defaultNullableOf() noexcept {
    if constexpr (std::is_pointer_v<A>) {
        return true;
    } else if constexpr (IsOptional<std::remove_cv_t<A>>::value) {
        return true;
    } else {
        return false;
    }
}

// ========================= 叶子用户类型(依赖边用) =========================

template <typename Ty>
struct LeafTypeIdOf {
    static TypeId make() {
        if constexpr (std::is_pointer_v<Ty>) {
            return LeafTypeIdOf<std::remove_pointer_t<Ty>>::make();
        } else if constexpr (std::is_reference_v<Ty>) {
            return LeafTypeIdOf<std::remove_reference_t<Ty>>::make();
        } else if constexpr (IsSharedPtr<std::remove_cv_t<Ty>>::value) {
            return LeafTypeIdOf<typename std::remove_cv_t<Ty>::element_type>::make();
        } else if constexpr (IsUniquePtr<std::remove_cv_t<Ty>>::value) {
            return LeafTypeIdOf<typename std::remove_cv_t<Ty>::element_type>::make();
        } else if constexpr (IsWeakPtr<std::remove_cv_t<Ty>>::value) {
            return LeafTypeIdOf<typename std::remove_cv_t<Ty>::element_type>::make();
        } else if constexpr (IsOptional<std::remove_cv_t<Ty>>::value) {
            return LeafTypeIdOf<typename std::remove_cv_t<Ty>::value_type>::make();
        } else if constexpr (IsVector<std::remove_cv_t<Ty>>::value) {
            return LeafTypeIdOf<typename std::remove_cv_t<Ty>::value_type>::make();
        } else if constexpr (IsStringMap<std::remove_cv_t<Ty>>::value) {
            return LeafTypeIdOf<typename std::remove_cv_t<Ty>::mapped_type>::make();
        } else if constexpr (IsSet<std::remove_cv_t<Ty>>::value) {
            return LeafTypeIdOf<typename std::remove_cv_t<Ty>::value_type>::make();
        } else if constexpr (std::is_enum_v<Ty>) {
            return typeIdOf<Ty>(ModuleOf<Ty>::Value);
        } else if constexpr (std::is_class_v<Ty> &&
                             !std::is_same_v<Ty, std::string> &&
                             !std::is_convertible_v<Ty, std::string_view>) {
            return typeIdOf<Ty>(ModuleOf<Ty>::Value);
        } else {
            return TypeId{};
        }
    }
};

} // namespace impl

/**
 * @brief 单参数 → ParamMeta(形状驻留 + 叶子类型 + 默认存储策略)
 */
template <typename A>
[[nodiscard]] ParamMeta buildParam() {
    ParamMeta Param;
    Param.Shape    = TypeRegistry::instance().internShape(impl::GShapeNodeOf<A>);
    Param.LeafType = impl::LeafTypeIdOf<A>::make();
    Param.Storage  = impl::defaultStorageOf<A>();
    Param.Nullable = impl::defaultNullableOf<A>();
    return Param;
}

template <typename Tuple>
[[nodiscard]] std::vector<ParamMeta> buildParamsFromTuple();

template <typename... A>
[[nodiscard]] std::vector<ParamMeta> buildParamsFromTupleImpl(std::tuple<A...> *) {
    std::vector<ParamMeta> Out;
    Out.reserve(sizeof...(A));
    (Out.push_back(buildParam<A>()), ...);
    return Out;
}

/**
 * @brief 由参数类型元组构建 ParamMeta 表(编译期展开, 运行期驻留形状)
 */
template <typename Tuple>
[[nodiscard]] std::vector<ParamMeta> buildParamsFromTuple() {
    return buildParamsFromTupleImpl(static_cast<Tuple *>(nullptr));
}

// ========================= 注册条目描述符(宏展开产物) =========================
// 每个条目携带全部类别标志(仅所属类为 true), 供 fillOne 的 if constexpr 探测。

/**
 * @brief 方法条目(成员函数指针; 静态成员指针亦经 FunctionTraits 区分)
 */
template <auto FnPtr>
struct MethodEntry {
    static constexpr auto Fn = FnPtr;
    static constexpr bool IsMethod = true;
    static constexpr bool IsField = false;
    static constexpr bool IsCtor = false;
    static constexpr bool IsProperty = false;
    static constexpr bool IsFunction = false;
    static constexpr bool IsLambda = false;
    static constexpr bool IsOption = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = false;
    std::string_view Name;
    AttributeSet Attributes;
};

/**
 * @brief 字段条目(成员对象指针; IsBitField 供 FIELD_BIT 使用)
 */
template <auto FnPtr>
struct FieldEntry {
    static constexpr auto Fn = FnPtr;
    static constexpr bool IsMethod = false;
    static constexpr bool IsField = true;
    static constexpr bool IsCtor = false;
    static constexpr bool IsProperty = false;
    static constexpr bool IsFunction = false;
    static constexpr bool IsLambda = false;
    static constexpr bool IsOption = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = false;
    std::string_view Name;
    AttributeSet Attributes;
    bool IsBitField = false;
};

/**
 * @brief 构造器条目(参数类型在模板实参; 名字/属性在实例)
 */
template <typename Ty, typename... A>
struct CtorEntry {
    static constexpr bool IsMethod = false;
    static constexpr bool IsField = false;
    static constexpr bool IsCtor = true;
    static constexpr bool IsProperty = false;
    static constexpr bool IsFunction = false;
    static constexpr bool IsLambda = false;
    static constexpr bool IsOption = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = false;
    using Target = Ty;
    using Arguments = std::tuple<A...>;
    std::string_view Name;
    AttributeSet Attributes;
};

/**
 * @brief 属性条目(getter/setter 名字在实例; 由 fill 期按名解析成索引)
 */
struct PropertyEntry {
    static constexpr bool IsMethod = false;
    static constexpr bool IsField = false;
    static constexpr bool IsCtor = false;
    static constexpr bool IsProperty = true;
    static constexpr bool IsFunction = false;
    static constexpr bool IsLambda = false;
    static constexpr bool IsOption = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = false;
    std::string Name;
    std::string GetterName;
    std::string SetterName;   // 空 = 只读
    AttributeSet Attributes;
};

/**
 * @brief 自由函数条目
 */
template <auto FnPtr>
struct FunctionEntry {
    static constexpr auto Fn = FnPtr;
    static constexpr bool IsMethod = false;
    static constexpr bool IsField = false;
    static constexpr bool IsCtor = false;
    static constexpr bool IsProperty = false;
    static constexpr bool IsFunction = true;
    static constexpr bool IsLambda = false;
    static constexpr bool IsOption = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt = false;
    static constexpr bool IsAttrsOpt = false;
    std::string_view Name;
    AttributeSet Attributes;
};

// ========================= 重载成组 =========================

/**
 * @brief 把方法并入同名重载组(无则建组)
 * @param Groups 组表
 * @param Name 方法名
 * @param Method 方法元信息
 * @return 组索引
 */
[[nodiscard]] inline size_t mergeIntoGroup(std::vector<OverloadGroup> &Groups,
                                           std::string_view Name,
                                           MethodMeta &&Method) {
    for (size_t Index = 0; Index < Groups.size(); ++Index) {
        if (Groups[Index].Name == Name) {
            Groups[Index].Overloads.push_back(std::move(Method));
            return Index;
        }
    }
    OverloadGroup Group;
    Group.Name = std::string{Name};
    Group.Overloads.push_back(std::move(Method));
    Groups.push_back(std::move(Group));
    return Groups.size() - 1;
}

} // namespace infra
