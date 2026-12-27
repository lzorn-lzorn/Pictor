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
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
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
    bool IsBinaryBlock = false;   // serde::binary_block: 整段字节进出, 不逐元素装箱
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

// REFL_TYPE 的 spec 元组是"选项 + 条目"混排; 桥只收集纯条目中的字段。

/**
 * @brief 二进制块字段桥: std::vector<平凡可拷贝元素> ↔ SerdeBinary 节点。
 * @note 元素按"原始字节"整体进出(内存布局 = 文件布局, 与 GPU 上传布局
 *       一致); 反序列化校验字节数是元素大小的整数倍, 布局变更须升
 *       serde::schema_version。元素类型平凡性在编译期 static_assert 锁死。
 */
template <typename Ty, typename Entry>
[[nodiscard]] FieldBridge makeBinaryBlockFieldBridge(const Entry &EntryValue) {
    using Field = std::decay_t<decltype(std::declval<Ty &>() .* Entry::Fn)>;
    if constexpr (IsStdVector<Field>::Value) {
        using Element = typename Field::value_type;
        static_assert(std::is_trivially_copyable_v<Element>,
                      "serde::binary_block element must be trivially copyable");
        FieldBridge Bridge;
        Bridge.Name = std::string{EntryValue.Name};
        Bridge.IsBinaryBlock = true;
        Bridge.ToAdt = +[](const void *Self, SerdeADT &Out) {
            Field const &Vec = static_cast<const Ty *>(Self)->*Entry::Fn;
            SerdeBinary Bytes(Vec.size() * sizeof(Element));
            if (!Vec.empty()) {
                std::memcpy(Bytes.data(), Vec.data(), Vec.size() * sizeof(Element));
            }
            Out = SerdeADT{std::move(Bytes)};
        };
        Bridge.FromAdt = +[](void *Self, const SerdeADT &In, std::string &Err) {
            // 字段名由 readReflectedFields 统一前缀(无捕获 lambda 不引用运行时名字)
            if (!In.isBinary()) {
                Err = "expects binary block";
                return;
            }
            SerdeBinary const &Bytes = In.asBinary();
            if (Bytes.size() % sizeof(Element) != 0) {
                Err = "binary size " + std::to_string(Bytes.size())
                      + " is not a multiple of element size " + std::to_string(sizeof(Element));
                return;
            }
            Field &Vec = static_cast<Ty *>(Self)->*Entry::Fn;
            Vec.resize(Bytes.size() / sizeof(Element));
            if (!Bytes.empty()) {
                std::memcpy(Vec.data(), Bytes.data(), Bytes.size());
            }
        };
        return Bridge;
    } else {
        // 属性为运行期信息, 编译期只能按字段类型守卫: 误标在非 vector
        // 字段上时回退普通桥(正确性不受影响, 仅失去整块优化)
        return makeFieldBridge<Ty>(EntryValue);
    }
}

template <typename Ty, typename Entry>
void collectSpecFieldBridge(std::vector<FieldBridge> &Out, const Entry &EntryValue) {
    if constexpr (!Entry::IsOption) {
        if constexpr (Entry::IsField) {
            // serde::binary_block 字段走整块路径; 其余走逐值反射路径
            if (EntryValue.Attributes.has("serde::binary_block")) {
                Out.push_back(makeBinaryBlockFieldBridge<Ty>(EntryValue));
            } else {
                Out.push_back(makeFieldBridge<Ty>(EntryValue));
            }
        }
    }
}

/**
 * @brief 注册类型的 serde 桥(由 Producer::registerType 调用)
 * @tparam Ty 已 REFL_TYPE 的类型(本函数在注册 TU 内实例化字段 thunk)
 * @param Meta 注册表 TypeMeta 指针
 * @note spec 元组中选项(ModuleOpt/BaseOpt/AttrsOpt)与条目混排,
 *       经 IsOption 编译期过滤; 字段条目在定义 TU 内实例化擦除 thunk
 */
template <typename Ty>
void registerReflectBridge(const TypeMeta *Meta) {
    std::vector<FieldBridge> Bridges;
    std::apply(
        [&](const auto &...Entry) {
            (collectSpecFieldBridge<Ty>(Bridges, Entry), ...);
        },
        Ty::reflect_spec);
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
                    // 错误统一补字段上下文(桥 thunk 为无捕获函数指针,
                    // 不携带运行时字段名)
                    if (!Err.empty() && !Err.starts_with("field '")) {
                        Err = "field '" + Field.Name + "': " + Err;
                    }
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
            SerdeADT Out{std::move(Members)};
            // 注册类型对象携带类型身份与 schema 版本(二进制后端编码进对象头,
            // 文本后端忽略; 反序列化侧做类型混淆与新版本拒绝校验)
            Out.metadata().TypeHash = Meta->Id.Hash;
            if (auto const Version = Meta->Attributes.get<int64_t>("serde::schema_version")) {
                if (*Version >= 0) {
                    Out.metadata().SchemaVersion = static_cast<uint32_t>(*Version);
                }
            }
            return Out;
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
            // 类型/schema 校验(二进制后端写入对象元数据; 文本后端不携带则跳过):
            //   * TypeHash 不匹配 = 负载类型混淆, 显式拒绝;
            //   * SchemaVersion 新于读者 = 显式拒绝(旧于读者: 未知字段跳过,
            //     缺失字段走缺省值, 前向兼容)
            if (Value.hasMetadata()) {
                SerdeMetadata const &MetaData = Value.metadata();
                if (MetaData.TypeHash && *MetaData.TypeHash != Meta->Id.Hash) {
                    return std::unexpected("serde: payload type hash mismatch for '"
                                           + Meta->Id.QualifiedName + "'");
                }
                if (MetaData.SchemaVersion) {
                    uint32_t CurrentVersion = 0;
                    if (auto const Version =
                            Meta->Attributes.get<int64_t>("serde::schema_version")) {
                        if (*Version >= 0) {
                            CurrentVersion = static_cast<uint32_t>(*Version);
                        }
                    }
                    if (*MetaData.SchemaVersion > CurrentVersion) {
                        return std::unexpected(
                            "serde: payload schema version "
                            + std::to_string(*MetaData.SchemaVersion)
                            + " is newer than reader (" + std::to_string(CurrentVersion)
                            + ") for '" + Meta->Id.QualifiedName + "'");
                    }
                }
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
                int64_t const Raw = Value.asInt();
                if constexpr (std::is_unsigned_v<Ty>) {
                    if (Raw < 0) {
                        return std::unexpected("fromAdt: negative integer for unsigned target");
                    }
                    if (static_cast<uint64_t>(Raw) > std::numeric_limits<Ty>::max()) {
                        return std::unexpected("fromAdt: integer out of range");
                    }
                } else {
                    if (Raw < static_cast<int64_t>(std::numeric_limits<Ty>::min())
                        || Raw > static_cast<int64_t>(std::numeric_limits<Ty>::max())) {
                        return std::unexpected("fromAdt: integer out of range");
                    }
                }
                return static_cast<Ty>(Raw);
            }
            if (Value.isUint()) {
                uint64_t const Raw = Value.asUint();
                if constexpr (std::is_unsigned_v<Ty>) {
                    if (Raw > std::numeric_limits<Ty>::max()) {
                        return std::unexpected("fromAdt: integer out of range");
                    }
                } else {
                    if (Raw > static_cast<uint64_t>(std::numeric_limits<Ty>::max())) {
                        return std::unexpected("fromAdt: integer out of range");
                    }
                }
                return static_cast<Ty>(Raw);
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
