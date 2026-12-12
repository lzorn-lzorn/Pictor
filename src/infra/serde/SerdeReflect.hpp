#ifndef INFRA_SERDE_SERDEREFLECT_HPP_
#define INFRA_SERDE_SERDEREFLECT_HPP_

#include <infra/reflect/TypeInfo.hpp>
#include <infra/serde/SerdeADT.hpp>
#include <infra/common/Exception.hpp>

#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace infra{
// ========================= 类型检测（toAdt/fromAdt 用） =========================
namespace serde{
// 说明：std::false_type / std::true_type 的成员是 value（小写），本文件统一以 Value 暴露
//       （与 NameOf / VariablesOf / FunctionsOf 保持一致），否则 ::Value 不是合法成员。
template<typename Ty, typename = void>
struct IsReflected : std::false_type {
    static constexpr bool Value = false;
};

template<typename Ty>
struct IsReflected<Ty, std::void_t<decltype(Ty::reflect_variables)> > : std::true_type {
    static constexpr bool Value = true;
};

template<typename Ty>
struct IsStdVector : std::false_type {
    static constexpr bool Value = false;
};

template<typename Ty, typename A>
struct IsStdVector<std::vector<Ty, A> > : std::true_type {
    static constexpr bool Value = true;
};

template<typename Ty>
struct IsStdOptional : std::false_type {
    static constexpr bool Value = false;
};

template<typename Ty>
struct IsStdOptional<std::optional<Ty> > : std::true_type {
    static constexpr bool Value = true;
};

template<typename Ty>
struct IsStringMap : std::false_type {
    static constexpr bool Value = false;
};

template<typename V, typename... R>
struct IsStringMap<std::map<std::string, V, R...> > : std::true_type {
    static constexpr bool Value = true;
};

template<typename V, typename... R>
struct IsStringMap<std::unordered_map<std::string, V, R...> > : std::true_type {
    static constexpr bool Value = true;
};
} // namespace serde

// ========================= 业务类型 -> SerdeADT（反射驱动） =========================
template<typename Ty>
SerdeADT toAdt(const Ty &Obj);

namespace serde{
// @notice 反射成员遍历的仿函数
template<typename Ty>
struct ToAdtMemberCollector {
    SerdeObject *Members;

    template<typename Member>
    void operator()(const char *Name, const Member &Value) const {
        Members->emplace_back(Name, toAdt(Value));
    }
};

template<typename Ty>
SerdeADT toAdtImpl(const Ty &Obj) {
    if constexpr (IsReflected<Ty>::Value) {
        SerdeObject Members;
        ToAdtMemberCollector<Ty> Collector;
        Collector.Members = &Members;
        TypeInfo<Ty>::forEachMembers(Obj, Collector);
        return SerdeADT{std::move(Members)};
    } else if constexpr (IsStdVector<Ty>::Value) {
        SerdeArray Arr;
        for (const auto &E: Obj)
            Arr.push_back(toAdt(E));
        return SerdeADT{std::move(Arr)};
    } else if constexpr (IsStdOptional<Ty>::Value) {
        return Obj ? toAdt(*Obj) : SerdeADT{nullptr};
    } else if constexpr (IsStringMap<Ty>::Value) {
        SerdeObject M;
        for (const auto &[Key, Value]: Obj)
            M.emplace_back(Key, toAdt(Value));
        return SerdeADT{std::move(M)};
    } else {
        return SerdeADT{Obj}; // 标量
    }
}
} // namespace serde

template<typename Ty>
SerdeADT toAdt(const Ty &Obj) {
    return serde::toAdtImpl(Obj);
}

// ========================= SerdeADT -> 业务类型（反射驱动） =========================
template<typename Ty>
std::expected<Ty, std::string> fromAdt(const SerdeADT &Value);

namespace serde{
// @notice 反射成员写回的仿函数
//   有异常构建: 成员转换失败直接抛(由 fromAdtImpl 的 catch 转回 expected);
//   无异常构建: 经 Error 通道把错误带回 fromAdtImpl(保持可恢复), 不再抛。
template<typename Ty>
struct FromAdtMemberSetter {
    const SerdeADT *Value;
    mutable std::string Error; // 无异常构建下的错误通道(operator() 为 const)

    template<typename Member>
    void operator()(const char *Name, Member &MemberRef) const {
#if !HAS_EXCEPTIONS
        if (!Error.empty()) {
            return; // 已有成员失败: 跳过后续成员
        }
#endif
        if (const SerdeADT *F = Value->find(Name)) {
            std::expected<std::decay_t<Member>, std::string> R =
                fromAdt<std::decay_t<Member> >(*F);
            if (!R) {
#if HAS_EXCEPTIONS
                throwRuntimeErrorException(std::source_location::current(), "{}", R.error());
#else
                Error = std::move(R.error());
                return;
#endif
            }
            MemberRef = std::move(*R);
        }
    }
};

// @notice 浮点 -> 整型: 先查有限性与 [min,max] 范围, 不可表示时返回 expected
//        错误(不再走未定义行为)。64 位整型边界无法用 double 精确表达(最大值会向
//        2^63 / 2^64 舍入), 因此 64 位宽度改用 2 的幂严格上界比较; 其余宽度
//        min/max 在 double 中精确可表示, 直接与 numeric_limits 比较。
template<typename IntTy>
std::expected<IntTy, std::string> integralFromDouble(double D) {
    using Limits = std::numeric_limits<IntTy>;
    if (!std::isfinite(D))
        return std::unexpected("fromAdt: non-finite number cannot convert to integer");
    if constexpr (sizeof(IntTy) >= 8) {
        if constexpr (std::is_signed_v<IntTy>) {
            if (D < -0x1p63 || D >= 0x1p63)
                return std::unexpected("fromAdt: number out of range for integer");
        } else {
            if (D < 0.0 || D >= 0x1p64)
                return std::unexpected("fromAdt: number out of range for integer");
        }
    } else {
        if (D < static_cast<double>(Limits::min()) || D > static_cast<double>(Limits::max()))
            return std::unexpected("fromAdt: number out of range for integer");
    }
    return static_cast<IntTy>(D);
}

template<typename Ty>
std::expected<Ty, std::string> fromAdtImpl(const SerdeADT &Value) {
    if constexpr (IsReflected<Ty>::Value) {
#if HAS_EXCEPTIONS
        try {
            if (!Value.isObject())
                return std::unexpected("expected object for reflected type");
            Ty Obj{};
            FromAdtMemberSetter<Ty> Setter;
            Setter.Value = &Value;
            TypeInfo<Ty>::forEachMembers(Obj, Setter);
            return Obj;
        }
        catch (const std::exception &E) {
            return std::unexpected(E.what());
        }
#else
        // 无异常构建: 成员失败经 Error 通道收集, 保持可恢复(不再依赖异常展开)。
        if (!Value.isObject())
            return std::unexpected("expected object for reflected type");
        Ty Obj{};
        FromAdtMemberSetter<Ty> Setter;
        Setter.Value = &Value;
        TypeInfo<Ty>::forEachMembers(Obj, Setter);
        if (!Setter.Error.empty())
            return std::unexpected(std::move(Setter.Error));
        return Obj;
#endif
    } else if constexpr (IsStdVector<Ty>::Value) {
        if (!Value.isArray())
            return std::unexpected("expected array");
        Ty Vec;
        for (const auto &E: Value.asArray()) {
            std::expected<typename Ty::value_type, std::string> R =
                fromAdt<typename Ty::value_type>(E);
            if (!R)
                return std::unexpected(R.error());
            Vec.push_back(std::move(*R));
        }
        return Vec;
    } else if constexpr (IsStdOptional<Ty>::Value) {
        if (Value.isNull())
            return Ty{};
        std::expected<typename Ty::value_type, std::string> R =
            fromAdt<typename Ty::value_type>(Value);
        if (!R)
            return std::unexpected(R.error());
        return Ty{std::move(*R)};
    } else if constexpr (IsStringMap<Ty>::Value) {
        if (!Value.isObject())
            return std::unexpected("expected object");
        Ty M;
        for (const auto &[Key, Item]: Value.asObject()) {
            std::expected<typename Ty::mapped_type, std::string> R =
                fromAdt<typename Ty::mapped_type>(Item);
            if (!R)
                return std::unexpected(R.error());
            M.emplace(Key, std::move(*R));
        }
        return M;
    } else {
        // ---- 标量分派: 字符串 > 布尔 > 整数 > 浮点 > 不支持 ----
        if constexpr (std::is_same_v<Ty, std::string>) {
            if (!Value.isString())
                return std::unexpected("expected string");
            return Value.asString();
        } else if constexpr (std::is_same_v<Ty, bool>) {
            if (!Value.isBool())
                return std::unexpected("expected bool");
            return Value.asBool();
        } else if constexpr (std::is_integral_v<Ty>) {
            if (Value.isInt())
                return static_cast<Ty>(Value.asInt());
            if (Value.isUint())
                return static_cast<Ty>(Value.asUint());
            if (Value.isDouble())
                return integralFromDouble<Ty>(Value.asDouble());
            return std::unexpected("expected integer");
        } else if constexpr (std::is_floating_point_v<Ty>) {
            if (Value.isDouble())
                return static_cast<Ty>(Value.asDouble());
            if (Value.isInt())
                return static_cast<Ty>(Value.asInt());
            if (Value.isUint())
                return static_cast<Ty>(Value.asUint());
            return std::unexpected("expected number");
        } else {
            (void) Value;
            return std::unexpected("fromAdt: unsupported type");
        }
    }
}
} // namespace serde

template<typename Ty>
std::expected<Ty, std::string> fromAdt(const SerdeADT &Value) {
    return serde::fromAdtImpl<Ty>(Value);
}

// 抛异常版（供运行时 invoke 内部使用）
template<typename Ty>
Ty valueCast(const SerdeADT &Value) {
    std::expected<Ty, std::string> R = fromAdt<Ty>(Value);
    if (!R)
        throwRuntimeErrorException(std::source_location::current(), "{}", R.error());
    return std::move(*R);
}
} // namespace infra
#endif
