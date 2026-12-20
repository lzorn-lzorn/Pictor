#ifndef INFRA_SERDE_SERDEREFLECT_HPP_
#define INFRA_SERDE_SERDEREFLECT_HPP_

//
// SerdeReflect.hpp — 反射驱动的格式无关转换(形状驱动改造版)。
//
// 分层: 反射只提供"静态事实"(TypeMeta/形状/访问器), 本文件是它的第一个
// 消费者 —— 对已注册类型按运行时元数据遍历字段(含基类链偏移调整), 对
// 未注册类型保留模板类别回退(vector/optional/map/标量), toAdt/fromAdt
// 入口签名与旧版一致(兼容既有显式特化)。
//
// 与 Producer 的接线: Producer::registerType 在 define 后调用
// serde::registerReflectBridge<Ty>, 把每个字段的 toAdt/fromAdt 擦除 thunk
// 注入桥表 —— 模板只在定义 TU 内实例化, 序列化本体是读元数据的普通代码。

#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <infra/common/Exception.hpp>
#include <infra/reflect/Entry.hpp>
#include <infra/reflect/Registry.hpp>
#include <infra/reflect/TypeMeta.hpp>
#include <infra/serde/SerdeADT.hpp>

namespace infra {

template <typename Ty>
SerdeADT toAdt(const Ty &Obj);

template <typename Ty>
std::expected<Ty, std::string> fromAdt(const SerdeADT &Value);

namespace serde {

// ========================= 未注册类型的模板类别检测 =========================
template <typename Ty>
struct IsStdVector : std::false_type {
    static constexpr bool Value = false;
};

template <typename Ty, typename A>
struct IsStdVector<std::vector<Ty, A>> : std::true_type {
    static constexpr bool Value = true;
};

template <typename Ty>
struct IsStdOptional : std::false_type {
    static constexpr bool Value = false;
};

template <typename Ty>
struct IsStdOptional<std::optional<Ty>> : std::true_type {
    static constexpr bool Value = true;
};

template <typename Ty>
struct IsStringMap : std::false_type {
    static constexpr bool Value = false;
};

template <typename V, typename... R>
struct IsStringMap<std::map<std::string, V, R...>> : std::true_type {
    static constexpr bool Value = true;
};

template <typename V, typename... R>
struct IsStringMap<std::unordered_map<std::string, V, R...>> : std::true_type {
    static constexpr bool Value = true;
};

// ========================= 字段桥: 每注册类型一张擦除 thunk 表 =========================

/**
 * @brief 单个字段的双向转换 thunk(在定义 TU 内按字段类型实例化)
 */
struct FieldBridge {
    std::string Name;
    void (*ToAdt)(const void *Self, SerdeADT &Out) = nullptr;
    void (*FromAdt)(void *Self, const SerdeADT &In, std::string &Err) = nullptr;
};

/**
 * @brief 桥表(键 = 注册表 TypeMeta 指针; 注册期写, 运行期读)
 */
class SerdeBridgeTable {
public:
    static SerdeBridgeTable &instance() {
        static SerdeBridgeTable Table;
        return Table;
    }

    void registerBridge(const TypeMeta *Meta, std::vector<FieldBridge> Fields) {
        std::scoped_lock Lock(Mutex);
        Bridges[Meta] = std::move(Fields);
    }

    [[nodiscard]] const std::vector<FieldBridge> *bridgeOf(const TypeMeta *Meta) const {
        std::scoped_lock Lock(Mutex);
        const auto It = Bridges.find(Meta);
        return It == Bridges.end() ? nullptr : &It->second;
    }

    void clear() {
        std::scoped_lock Lock(Mutex);
        Bridges.clear();
    }

private:
    mutable std::mutex Mutex;
    std::unordered_map<const TypeMeta *, std::vector<FieldBridge>> Bridges;
};

/**
 * @brief 查类型的字段桥(未注册/无桥返回 nullptr)
 */
[[nodiscard]] inline const std::vector<FieldBridge> *bridgeOf(const TypeMeta *Meta) {
    return SerdeBridgeTable::instance().bridgeOf(Meta);
}

template <typename Ty, typename Entry>
[[nodiscard]] FieldBridge makeFieldBridge(const Entry &EntryValue) {
    using Field = std::decay_t<decltype(std::declval<Ty &>() .* Entry::Fn)>;
    constexpr bool IsConstField =
        std::is_const_v<std::remove_reference_t<decltype(std::declval<Ty &>() .* Entry::Fn)>>;
    FieldBridge Bridge;
    Bridge.Name = std::string{EntryValue.Name};
    Bridge.ToAdt = +[](const void *Self, SerdeADT &Out) {
        Out = toAdt((*static_cast<const Ty *>(Self)).*Entry::Fn);
    };
    if constexpr (!IsConstField) {
        Bridge.FromAdt = +[](void *Self, const SerdeADT &In, std::string &Err) {
            auto Result = fromAdt<Field>(In);
            if (!Result) {
                Err = std::move(Result.error());
                return;
            }
            (static_cast<Ty *>(Self)->*Entry::Fn) = std::move(*Result);
        };
    }
    return Bridge;
}

template <typename Ty, typename Entry>
void collectFieldBridge(std::vector<FieldBridge> &Out, const Entry &EntryValue) {
    if constexpr (Entry::IsField) {
        Out.push_back(makeFieldBridge<Ty>(EntryValue));
    }
}

template <typename Ty, typename Tuple, size_t... I>
void collectFieldBridgesImpl(std::vector<FieldBridge> &Out, const Tuple &Entries,
                             std::index_sequence<I...>) {
    (collectFieldBridge<Ty>(Out, std::get<I>(Entries)), ...);
}

/**
 * @brief 注册类型的 serde 桥(由 Producer::registerType 调用)
 * @tparam Ty 已 REFLECT_EXPORT 的类型(本函数在注册 TU 内实例化字段 thunk)
 * @param Meta 注册表 TypeMeta 指针
 */
template <typename Ty>
void registerReflectBridge(const TypeMeta *Meta) {
    std::vector<FieldBridge> Bridges;
    collectFieldBridgesImpl<Ty>(Bridges, Ty::reflect_entries,
        std::make_index_sequence<std::tuple_size_v<
            std::decay_t<decltype(Ty::reflect_entries)>>>{});
    SerdeBridgeTable::instance().registerBridge(Meta, std::move(Bridges));
}

// ========================= 运行时元数据遍历(含基类链) =========================

/**
 * @brief 对象 → 成员表(本类型字段 + 基类链递归; 虚基走调整函数)
 */
inline void writeReflectedFields(const TypeMeta *Meta, const void *Obj, SerdeObject &Out) {
    if (const std::vector<FieldBridge> *Bridge = bridgeOf(Meta)) {
        for (const FieldBridge &Field : *Bridge) {
            SerdeADT Item;
            Field.ToAdt(Obj, Item);
            Out.emplace_back(Field.Name, std::move(Item));
        }
    }
    for (const BaseMeta &Base : Meta->Bases) {
        if (!Base.Target) {
            continue;
        }
        const void *BasePtr = Base.IsVirtual
                                  ? Base.AdjustToBase(const_cast<void *>(Obj))
                                  : static_cast<const std::byte *>(Obj) + Base.Offset;
        writeReflectedFields(Base.Target, BasePtr, Out);
    }
}

/**
 * @brief 成员表 → 对象(字段名匹配写回; 错误通道累积, 异常构建同样可用)
 */
inline void readReflectedFields(const TypeMeta *Meta, void *Obj, const SerdeADT &Value,
                                std::string &Err) {
    if (const std::vector<FieldBridge> *Bridge = bridgeOf(Meta)) {
        for (const FieldBridge &Field : *Bridge) {
            if (!Err.empty()) {
                return;
            }
            if (const SerdeADT *Item = Value.find(Field.Name)) {
                if (Field.FromAdt) {
                    Field.FromAdt(Obj, *Item, Err);
                } else if (!Item->isNull()) {
                    Err = "field '" + Field.Name + "' is not writable";
                }
            }
        }
    }
    for (const BaseMeta &Base : Meta->Bases) {
        if (!Err.empty() || !Base.Target) {
            return;
        }
        void *BasePtr = Base.IsVirtual
                            ? Base.AdjustToBase(Obj)
                            : static_cast<std::byte *>(Obj) + Base.Offset;
        readReflectedFields(Base.Target, BasePtr, Value, Err);
    }
}

// ========================= 业务类型 -> SerdeADT =========================

template <typename Ty>
SerdeADT toAdtImpl(const Ty &Obj);

} // namespace serde

template <typename Ty>
SerdeADT toAdt(const Ty &Obj) {
    return serde::toAdtImpl(Obj);
}

namespace serde {

template <typename Ty>
SerdeADT toAdtImpl(const Ty &Obj) {
    // 已注册类型: 运行时元数据驱动(枚举 → 底层整型; 类 → 字段遍历 + 基类链)
    if (const TypeMeta *Meta = metaOf<Ty>()) {
        if (Meta->Kind == ETypeKind::Enum) {
            if (!Meta->Ops.ToUnderlying) {
                throwInvalidArgumentException(std::source_location::current(),
                                              "serde: enum '{}' without underlying bridge",
                                              Meta->Id.QualifiedName);
            }
            return SerdeADT{static_cast<int64_t>(
                Meta->Ops.ToUnderlying(static_cast<const void *>(&Obj)))};
        }
        if (bridgeOf(Meta)) {
            SerdeObject Members;
            writeReflectedFields(Meta, static_cast<const void *>(&Obj), Members);
            return SerdeADT{std::move(Members)};
        }
    }
    // 未注册类型: 模板类别回退
    if constexpr (IsStdVector<Ty>::Value) {
        SerdeArray Arr;
        for (const auto &Element : Obj) {
            Arr.push_back(toAdt(Element));
        }
        return SerdeADT{std::move(Arr)};
    } else if constexpr (IsStdOptional<Ty>::Value) {
        return Obj ? toAdt(*Obj) : SerdeADT{nullptr};
    } else if constexpr (IsStringMap<Ty>::Value) {
        SerdeObject Members;
        for (const auto &[Key, Item] : Obj) {
            Members.emplace_back(Key, toAdt(Item));
        }
        return SerdeADT{std::move(Members)};
    } else {
        // 标量/平凡类型直通; 不可构造(未注册类) → 运行期错误(与 fromAdt 语义对齐)
        if constexpr (requires { SerdeADT{Obj}; }) {
            return SerdeADT{Obj};
        } else {
            throwInvalidArgumentException(std::source_location::current(),
                                          "serde: cannot convert unregistered type '{}'",
                                          impl::qualifiedNameOf<Ty>());
        }
    }
}

} // namespace serde

// ========================= SerdeADT -> 业务类型 =========================

namespace serde {

// 浮点 -> 整型: 先查有限性与范围, 不可表示时返回 expected 错误(避免 UB)。
template <typename IntTy>
std::expected<IntTy, std::string> integralFromDouble(double D) {
    using Limits = std::numeric_limits<IntTy>;
    if (!std::isfinite(D)) {
        return std::unexpected("fromAdt: non-finite number cannot convert to integer");
    }
    if constexpr (sizeof(IntTy) >= 8) {
        if constexpr (std::is_signed_v<IntTy>) {
            if (D < -0x1p63 || D >= 0x1p63) {
                return std::unexpected("fromAdt: number out of range for integer");
            }
        } else {
            if (D < 0.0 || D >= 0x1p64) {
                return std::unexpected("fromAdt: number out of range for integer");
            }
        }
    } else {
        if (D < static_cast<double>(Limits::min()) || D > static_cast<double>(Limits::max())) {
            return std::unexpected("fromAdt: number out of range for integer");
        }
    }
    return static_cast<IntTy>(D);
}

template <typename Ty>
std::expected<Ty, std::string> fromAdtImpl(const SerdeADT &Value) {
    // 已注册类型: 运行时元数据驱动
    if (const TypeMeta *Meta = metaOf<Ty>()) {
        if (Meta->Kind == ETypeKind::Enum) {
            if (!Value.isInt() && !Value.isUint()) {
                return std::unexpected("expected integer for enum");
            }
            if (!Meta->Ops.FromUnderlying) {
                return std::unexpected("enum without underlying bridge");
            }
            const int64_t Raw = Value.isInt() ? Value.asInt()
                                              : static_cast<int64_t>(Value.asUint());
            Ty Obj{};
            Meta->Ops.FromUnderlying(static_cast<void *>(&Obj), Raw);
            return Obj;
        }
        if (bridgeOf(Meta)) {
            if (!Value.isObject()) {
                return std::unexpected("expected object for reflected type");
            }
            Ty Obj{};
            std::string Err;
            readReflectedFields(Meta, static_cast<void *>(&Obj), Value, Err);
            if (!Err.empty()) {
                return std::unexpected(std::move(Err));
            }
            return Obj;
        }
    }
    // 未注册类型: 模板类别回退
    if constexpr (IsStdVector<Ty>::Value) {
        if (!Value.isArray()) {
            return std::unexpected("expected array");
        }
        Ty Vec;
        for (const auto &Element : Value.asArray()) {
            std::expected<typename Ty::value_type, std::string> Result =
                fromAdt<typename Ty::value_type>(Element);
            if (!Result) {
                return std::unexpected(Result.error());
            }
            Vec.push_back(std::move(*Result));
        }
        return Vec;
    } else if constexpr (IsStdOptional<Ty>::Value) {
        if (Value.isNull()) {
            return Ty{};
        }
        std::expected<typename Ty::value_type, std::string> Result =
            fromAdt<typename Ty::value_type>(Value);
        if (!Result) {
            return std::unexpected(Result.error());
        }
        return Ty{std::move(*Result)};
    } else if constexpr (IsStringMap<Ty>::Value) {
        if (!Value.isObject()) {
            return std::unexpected("expected object");
        }
        Ty Map;
        for (const auto &[Key, Item] : Value.asObject()) {
            std::expected<typename Ty::mapped_type, std::string> Result =
                fromAdt<typename Ty::mapped_type>(Item);
            if (!Result) {
                return std::unexpected(Result.error());
            }
            Map.emplace(Key, std::move(*Result));
        }
        return Map;
    } else {
        // 标量分派: 字符串 > 布尔 > 整数 > 浮点 > 不支持
        if constexpr (std::is_same_v<Ty, std::string>) {
            if (!Value.isString()) {
                return std::unexpected("expected string");
            }
            return Value.asString();
        } else if constexpr (std::is_same_v<Ty, bool>) {
            if (!Value.isBool()) {
                return std::unexpected("expected bool");
            }
            return Value.asBool();
        } else if constexpr (std::is_integral_v<Ty>) {
            if (Value.isInt()) {
                return static_cast<Ty>(Value.asInt());
            }
            if (Value.isUint()) {
                return static_cast<Ty>(Value.asUint());
            }
            if (Value.isDouble()) {
                return integralFromDouble<Ty>(Value.asDouble());
            }
            return std::unexpected("expected integer");
        } else if constexpr (std::is_floating_point_v<Ty>) {
            if (Value.isDouble()) {
                return static_cast<Ty>(Value.asDouble());
            }
            if (Value.isInt()) {
                return static_cast<Ty>(Value.asInt());
            }
            if (Value.isUint()) {
                return static_cast<Ty>(Value.asUint());
            }
            return std::unexpected("expected number");
        } else {
            (void)Value;
            return std::unexpected("fromAdt: unsupported type");
        }
    }
}

} // namespace serde

template <typename Ty>
std::expected<Ty, std::string> fromAdt(const SerdeADT &Value) {
    return serde::fromAdtImpl<Ty>(Value);
}

// 抛异常版(供运行时 invoke 内部使用)
template <typename Ty>
Ty valueCast(const SerdeADT &Value) {
    std::expected<Ty, std::string> Result = fromAdt<Ty>(Value);
    if (!Result) {
        throwRuntimeErrorException(std::source_location::current(), "{}", Result.error());
    }
    return std::move(*Result);
}

} // namespace infra

#endif // INFRA_SERDE_SERDEREFLECT_HPP_
