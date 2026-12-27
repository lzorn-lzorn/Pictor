#pragma once
// ============================================================================
// SerdeHelpers.hpp — 骨骼模块内部序列化工具(header-only, 不进公共 API)
// ============================================================================
//
// [职责]
//   infra/serde 二进制后端只认识 SerdeADT。本头提供模块内部的桥接原语:
//     * POD 数组 ↔ SerdeBinary(按值字节搬运; 后端契约为小端主机, 与
//       SerdeBinaryEngine 的"声明序 = 字节序"一致);
//     * SerdeADT ↔ 字节(经 getEngineFor(ESerdeBackend::Binary));
//     * 对象字段定位/类型校验(反序列化的防御层: 任意输入不崩溃)。
//   命名空间 infra::skeleton::impl 表示内部实现, 不随公共头导出。

#include <infra/serde/SerdeBinaryEngine.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>

#include <cstddef>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace infra::skeleton::impl {

/** @brief POD 数组 → SerdeBinary 字节块(需 trivially copyable)。 */
template <typename T>
[[nodiscard]] SerdeBinary podArrayToBinary(std::span<T const> Values)
{
    static_assert(std::is_trivially_copyable_v<T>, "T must be trivially copyable");
    SerdeBinary Out(Values.size() * sizeof(T));
    if (!Values.empty()) {
        std::memcpy(Out.data(), Values.data(), Values.size() * sizeof(T));
    }
    return Out;
}

/**
 * @brief SerdeBinary 字节块 → POD 数组(大小必须整除元素大小)。
 * @param What 诊断前缀(结构名/字段名)
 */
template <typename T>
[[nodiscard]] std::expected<std::vector<T>, std::string>
podArrayFromBinary(SerdeBinary const& Blob, char const* What)
{
    static_assert(std::is_trivially_copyable_v<T>, "T must be trivially copyable");
    if (Blob.size() % sizeof(T) != 0) {
        return std::unexpected(std::string(What)
                               + ": binary block size is not a multiple of element size");
    }
    std::vector<T> Out(Blob.size() / sizeof(T));
    if (!Out.empty()) {
        std::memcpy(Out.data(), Blob.data(), Blob.size());
    }
    return Out;
}

/** @brief SerdeADT → 字节(经二进制后端); 失败返回诊断。 */
[[nodiscard]] inline std::expected<std::vector<std::byte>, std::string>
serializeAdt(SerdeADT const& Adt)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("skeleton serde: binary backend unavailable");
    }
    return Engine->serializeBytes(Adt);
}

/** @brief 字节 → SerdeADT(经二进制后端, 全量界内校验); 失败返回诊断。 */
[[nodiscard]] inline std::expected<SerdeADT, std::string>
parseAdt(std::span<std::byte const> Bytes)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("skeleton serde: binary backend unavailable");
    }
    return Engine->parseBytes(Bytes);
}

/**
 * @brief 取对象字段; 根非对象/字段缺失返回诊断(反序列化防御)。
 * @param Root 应为 SerdeObject 的节点
 * @param Key  字段名
 * @return 字段节点指针(生命周期随 Root)
 */
[[nodiscard]] inline std::expected<SerdeADT const*, std::string>
requireField(SerdeADT const& Root, std::string_view Key)
{
    if (!Root.isObject()) {
        return std::unexpected("skeleton serde: root is not an object");
    }
    SerdeADT const* Value = Root.find(Key);
    if (!Value) {
        return std::unexpected("skeleton serde: missing field '" + std::string(Key) + "'");
    }
    return Value;
}

/** @brief 取 string 字段(类型不符报错)。 */
[[nodiscard]] inline std::expected<std::string, std::string>
requireStringField(SerdeADT const& Root, std::string_view Key)
{
    std::expected<SerdeADT const*, std::string> Field = requireField(Root, Key);
    if (!Field) {
        return std::unexpected(std::move(Field.error()));
    }
    if (!(*Field)->isString()) {
        return std::unexpected("skeleton serde: field '" + std::string(Key)
                               + "' is not a string");
    }
    return (*Field)->asString();
}

/** @brief 取 binary 字段(类型不符报错)。 */
[[nodiscard]] inline std::expected<SerdeBinary const*, std::string>
requireBinaryField(SerdeADT const& Root, std::string_view Key)
{
    std::expected<SerdeADT const*, std::string> Field = requireField(Root, Key);
    if (!Field) {
        return std::unexpected(std::move(Field.error()));
    }
    if (!(*Field)->isBinary()) {
        return std::unexpected("skeleton serde: field '" + std::string(Key)
                               + "' is not a binary block");
    }
    return &(*Field)->asBinary();
}

/** @brief 取 uint 字段(类型不符报错)。 */
[[nodiscard]] inline std::expected<uint64_t, std::string>
requireUintField(SerdeADT const& Root, std::string_view Key)
{
    std::expected<SerdeADT const*, std::string> Field = requireField(Root, Key);
    if (!Field) {
        return std::unexpected(std::move(Field.error()));
    }
    if (!(*Field)->isUint()) {
        return std::unexpected("skeleton serde: field '" + std::string(Key)
                               + "' is not an unsigned integer");
    }
    return (*Field)->asUint();
}

/** @brief 取 double 字段(类型不符报错)。 */
[[nodiscard]] inline std::expected<double, std::string>
requireDoubleField(SerdeADT const& Root, std::string_view Key)
{
    std::expected<SerdeADT const*, std::string> Field = requireField(Root, Key);
    if (!Field) {
        return std::unexpected(std::move(Field.error()));
    }
    if (!(*Field)->isDouble()) {
        return std::unexpected("skeleton serde: field '" + std::string(Key)
                               + "' is not a double");
    }
    return (*Field)->asDouble();
}

/** @brief 取 array 字段(类型不符报错)。 */
[[nodiscard]] inline std::expected<SerdeArray const*, std::string>
requireArrayField(SerdeADT const& Root, std::string_view Key)
{
    std::expected<SerdeADT const*, std::string> Field = requireField(Root, Key);
    if (!Field) {
        return std::unexpected(std::move(Field.error()));
    }
    if (!(*Field)->isArray()) {
        return std::unexpected("skeleton serde: field '" + std::string(Key)
                               + "' is not an array");
    }
    return &(*Field)->asArray();
}

} // namespace infra::skeleton::impl
