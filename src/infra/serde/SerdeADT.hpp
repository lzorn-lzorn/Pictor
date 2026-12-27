//
// SerdeADT.hpp — 序列化/反序列化的格式无关中间数据结构（Serde Abstract Data Type）
//
// 外部对象经由反射（SerdeReflect.hpp 的 toAdt/fromAdt）填充本结构；序列化后端
// （SerdeEngine）只认识 SerdeADT，不认识任何业务类型，从而实现“反射与序列化解耦”。
// 标量用 std::variant 存储，数组/对象用 std::unique_ptr 打破递归。
//

#ifndef INFRA_SERDE_ADT_HPP
#define INFRA_SERDE_ADT_HPP

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <infra/common/Common.hpp>

namespace infra{

// ============================================================================ //
// 基础类型                                                                      //
// ============================================================================ //

class SerdeADT;

using SerdeArray  = std::vector<SerdeADT>;
using SerdeObject = std::vector<std::pair<std::string, SerdeADT> >; // 保持插入顺序
using SerdeBinary = std::vector<std::byte>;

// 格式特定 / 值级覆盖信息
struct SerdeMetadata {
    std::optional<std::string> Tag;            // 类型标签（YAML/CBOR）
    std::vector<std::string> Comments;         // 注释
    std::optional<std::string> StringEncoding; // 本值字符串编码
    std::optional<std::string> Endianness;     // 本值字节序
    std::optional<std::string> Timezone;       // 本值时区
    std::optional<uint64_t> TypeHash;          // 反射类型身份(注册类型对象; 消费方校验类型混淆)
    std::optional<uint32_t> SchemaVersion;     // 反射类型 serde schema 版本(新于读者则拒绝)
};

class SerdeADT {
public:
    using Variant = std::variant<
        std::monostate,                        // null
        bool,                                  // boolean
        std::int64_t,                          // signed integer
        std::uint64_t,                         // unsigned integer
        double,                                // floating point
        std::string,                           // string（纯字节）
        SerdeBinary,                           // binary data
        std::chrono::system_clock::time_point, // date/time
        std::unique_ptr<SerdeArray>,           // array
        std::unique_ptr<SerdeObject> >;        // object

private:
    Variant Data;
    std::unique_ptr<SerdeMetadata> Metadata;

public:
    SerdeADT() : Data(std::monostate{}) {
    }

    SerdeADT(std::nullptr_t) : Data(std::monostate{}) {
    }

    SerdeADT(bool B) : Data(B) {
    }

    SerdeADT(double d) : Data(d) {
    }

    SerdeADT(float f) : Data(static_cast<double>(f)) {
    }

    // 所有整型统一收敛为 int64/uint64，避免 int -> {int64,uint64,double,bool} 二义性
    template <std::integral T>
        requires (!std::same_as<T, bool>)
    SerdeADT(T V) {
        if constexpr (std::is_signed_v<T>) {
            Data = static_cast<std::int64_t>(V);
        }
        else {
            Data = static_cast<std::uint64_t>(V);
        }
    }

    SerdeADT(std::string S) : Data(std::move(S)) {
    }

    SerdeADT(const char *S) : Data(std::string(S)) {
    }

    SerdeADT(SerdeBinary B) : Data(std::move(B)) {
    }

    SerdeADT(std::chrono::system_clock::time_point Tb) : Data(Tb) {
    }

    SerdeADT(SerdeArray Arr) : Data(std::make_unique<SerdeArray>(std::move(Arr))) {
    }

    SerdeADT(SerdeObject Obj) : Data(std::make_unique<SerdeObject>(std::move(Obj))) {
    }

    SerdeADT(const SerdeADT &Other)
        : Data(copyVariant(Other.Data)),
          Metadata(Other.Metadata ? std::make_unique<SerdeMetadata>(*Other.Metadata) : nullptr) {
    }

    SerdeADT &operator=(const SerdeADT &Other) {
        if (this != &Other) {
            Data     = copyVariant(Other.Data);
            Metadata = Other.Metadata ? std::make_unique<SerdeMetadata>(*Other.Metadata): nullptr;
        }
        return *this;
    }

    SerdeADT(SerdeADT &&) noexcept = default;

    SerdeADT &operator=(SerdeADT &&) noexcept = default;

    ~SerdeADT() = default;

    // ---------- 类型判断 ----------
    [[nodiscard]] bool isNull() const {
        return std::holds_alternative<std::monostate>(Data);
    }

    [[nodiscard]] bool isBool() const {
        return std::holds_alternative<bool>(Data);
    }

    [[nodiscard]] bool isInt() const {
        return std::holds_alternative<std::int64_t>(Data);
    }

    [[nodiscard]] bool isUint() const {
        return std::holds_alternative<std::uint64_t>(Data);
    }

    [[nodiscard]] bool isDouble() const {
        return std::holds_alternative<double>(Data);
    }

    [[nodiscard]] bool isNumber() const {
        return isInt() || isUint() || isDouble();
    }

    [[nodiscard]] bool isString() const {
        return std::holds_alternative<std::string>(Data);
    }

    [[nodiscard]] bool isBinary() const {
        return std::holds_alternative<SerdeBinary>(Data);
    }

    [[nodiscard]] bool isDatetime() const {
        return std::holds_alternative<std::chrono::system_clock::time_point>(Data);
    }

    [[nodiscard]] bool isArray() const {
        return std::holds_alternative<std::unique_ptr<SerdeArray> >(Data);
    }

    [[nodiscard]] bool isObject() const {
        return std::holds_alternative<std::unique_ptr<SerdeObject> >(Data);
    }

    // @brief: 试试它是不是某类型, 类型不符返回 nullptr, 不抛异常
    template <typename Ty>
    [[nodiscard]] const Ty *tryAs() const noexcept {
        return std::get_if<Ty>(&Data);   //
    }

    /**
     *
     * @usage: 从 SerdeADT A 中获取字符串, 类似 rust 的 match
     * std::string describe(const SerdeADT &A) {
     *     return A.match(overloaded{
     *         [](std::monostate)                    { return std::string{"null"}; },
     *         [](bool B)                            { return std::string{B ? "true" : "false"}; },
     *         [](std::int64_t I)                    { return std::to_string(I); },
     *         [](std::uint64_t U)                   { return std::to_string(U); },
     *         [](double D)                          { return std::to_string(D); },
     *         [](const std::string &S)              { return "\"" + S + "\""; },
     *         [](const SerdeBinary &)               { return std::string{"<binary>"}; },
     *         [](const std::chrono::system_clock::time_point &) { return std::string{"<datetime>"}; },
     *         [](const SerdeArray &Arr)             { return "<array(" + std::to_string(Arr.size()) + ")>"; },
     *         [](const SerdeObject &Obj)            { return "<object(" + std::to_string(Obj.size()) + ")>"; },
     *     });
     * }
     * 使用 [](const auto &)    { return xxx; }, 作为 default.
     *
     * std::int64_t sumInts(const SerdeADT &A) {
     *     return A.match(overloaded{
     *         [](const SerdeArray &Arr) {
     *             std::int64_t Total = 0;
     *             for (const SerdeADT &E : Arr)
     *                 Total += sumInts(E);
     *             return Total;
     *         },
     *         [](std::int64_t I)  { return I; },
     *         [](std::uint64_t U) { return static_cast<std::int64_t>(U); },
     *         [](const auto &)    { return std::int64_t{0}; },   // 兜底
     *     });
     * }
     */
    template <typename Callable>
    decltype(auto) match(Callable&& Fn) const {
        return std::visit(
            [&](auto const& Arg) -> decltype(auto) {
                using Ty = std::decay_t<decltype(Arg)>;

                if constexpr (std::is_same_v<Ty, std::unique_ptr<SerdeArray>> || std::is_same_v<Ty, std::unique_ptr<SerdeObject>>) {
                    if (!Arg) {
                        throwRuntimeErrorException("SerdeADT::match: null container");
                    }
                    return std::invoke(std::forward<Callable>(Fn), *Arg);
                }
                else {
                    return std::invoke(std::forward<Callable>(Fn), Arg);
                }
            },
            Data
        );
    }
    // ---------- 取值 ----------
    // 契约: 取值前必须先经 is*() 判型; 违反契约属不可恢复错误 —— 有异常抛
    // std::bad_variant_access, 关闭异常时终止(绝不返回错误类型的值)
    [[nodiscard]] bool asBool() const {
        if (const bool *P = std::get_if<bool>(&Data))
            return *P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] std::int64_t asInt() const {
        if (const std::int64_t *P = std::get_if<std::int64_t>(&Data))
            return *P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] std::uint64_t asUint() const {
        if (const std::uint64_t *P = std::get_if<std::uint64_t>(&Data))
            return *P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] double asDouble() const {
        if (const double *P = std::get_if<double>(&Data))
            return *P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] const std::string &asString() const {
        if (const std::string *P = std::get_if<std::string>(&Data))
            return *P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] const SerdeBinary &asBinary() const {
        if (const SerdeBinary *P = std::get_if<SerdeBinary>(&Data))
            return *P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] const std::chrono::system_clock::time_point &asDatetime() const {
        if (const std::chrono::system_clock::time_point *P =
                std::get_if<std::chrono::system_clock::time_point>(&Data))
            return *P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] const SerdeArray &asArray() const {
        if (const auto *P = std::get_if<std::unique_ptr<SerdeArray> >(&Data))
            return **P;
        throwBadVariantAccessException();
    }

    SerdeArray &asArray() {
        if (auto *P = std::get_if<std::unique_ptr<SerdeArray> >(&Data))
            return **P;
        throwBadVariantAccessException();
    }

    [[nodiscard]] const SerdeObject &asObject() const {
        if (const auto *P = std::get_if<std::unique_ptr<SerdeObject> >(&Data))
            return **P;
        throwBadVariantAccessException();
    }

    SerdeObject &asObject() {
        if (auto *P = std::get_if<std::unique_ptr<SerdeObject> >(&Data))
            return **P;
        throwBadVariantAccessException();
    }

    // ---------- 便捷访问 ----------
    [[nodiscard]] const SerdeADT *find(std::string_view Key) const {
        if (!isObject())
            return nullptr;
        for (const auto &[K, V]: asObject())
            if (K == Key)
                return &V;
        return nullptr;
    }

    SerdeADT *find(std::string_view Key) {
        if (!isObject())
            return nullptr;
        for (auto &[K, V]: asObject())
            if (K == Key)
                return &V;
        return nullptr;
    }

    // ---------- 元数据 ----------
    SerdeMetadata &metadata() {
        if (!Metadata)
            Metadata = std::make_unique<SerdeMetadata>();
        return *Metadata;
    }

    [[nodiscard]] const SerdeMetadata &metadata() const {
        static const SerdeMetadata Empty{};
        return Metadata ? *Metadata : Empty;
    }

    [[nodiscard]] bool hasMetadata() const {
        return Metadata != nullptr;
    }

private:
    static Variant copyVariant(const Variant &V) {
        return std::visit(
            [](const auto &Arg) -> Variant {
                      using T = std::decay_t<decltype(Arg)>;
                      if constexpr (std::is_same_v<T, std::unique_ptr<SerdeArray> >) {
                          return Arg ? std::make_unique<SerdeArray>(*Arg) : nullptr;
                      }
                      else if constexpr (std::is_same_v<T, std::unique_ptr<SerdeObject> >) {
                          return Arg ? std::make_unique<SerdeObject>(*Arg) : nullptr;
                      }
                      else {
                          return Arg;
                      }
                  },
                  V);
    }
};

} // namespace infra

#endif // INFRA_SERDE_ADT_HPP
