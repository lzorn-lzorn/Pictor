#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// TableData.hpp — 数据表列式中间表示(infra/asset/datatable 模块)
// ============================================================================
//
// [定位]
//   游戏数据表(CSV/Excel 翻译产物)的格式无关中间表示: 一张表 = 列元数据 +
//   列式数据 + 主键列号。负载二进制由本模块经 infra::serde 二进制后端
//   序列化(确定性), 作为 Asset(EAssetType::DataTable) 的负载字节。
//
// [列式布局]
//   TableColumnData 按列类型只使用对应向量:
//     Int32 / Int64 / Bool → Ints(int64_t; Bool 存 0/1)
//     Float64              → Doubles
//     String               → Strings
//   Present 恒有 RowCount 项(1 = 有值, 0 = 空); 空值只出现在
//   Nullable 列, 其对应向量中占位值(0/""/0.0)无意义。
//
// [不变量] ColumnData.size() == Columns.size(); 每列被使用向量的大小 ==
//   RowCount; Present 大小 == RowCount。serialize/buildIndex 入口校验,
//  违反即返回诊断信息。
//
// [主键哈希索引]
//   TableHashIndex 是开放寻址哈希表: Slots 存键哈希(0 = 空槽),
//   SlotRows 并行存行号; 容量为 2 的幂(≥ 2×RowCount)。键哈希 FNV-1a64:
//   Int 键对 8 字节小端字节序列、String 键对 UTF-8 字节序列; 哈希结果
//   恰为 0 时重映射到固定哨兵。buildIndex 拒绝空主键与重复主键。
//
// [确定性] 序列化字段序固定(声明序 = 字节序); 数值向量按小端原始字节
//   块(SerdeBinary)直写 —— 本格式面向小端平台(x86/ARM64/wasm)。
//
// [线程契约] 全部为纯函数 + 值返回, 无静态可变状态, 任意线程可并发调用。

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::datatable {

/** @brief 数据表列类型(值域固定, 持久化兼容)。 */
enum class ETableColumnType : uint8_t {
    Int32,    // 有符号 32 位整数(存于 Ints)
    Int64,    // 有符号 64 位整数(存于 Ints)
    Float64,  // 双精度浮点(存于 Doubles)
    Bool,     // 布尔(存于 Ints, 0/1)
    String,   // 字符串(存于 Strings)
};

/** @brief 列类型诊断文本(未知取值返回 "unknown")。 */
[[nodiscard]] constexpr std::string_view tableColumnTypeName(ETableColumnType Type) noexcept
{
    using namespace std::string_view_literals;
    switch (Type) {
    case ETableColumnType::Int32:   return "int32"sv;
    case ETableColumnType::Int64:   return "int64"sv;
    case ETableColumnType::Float64: return "float64"sv;
    case ETableColumnType::Bool:    return "bool"sv;
    case ETableColumnType::String:  return "string"sv;
    default:                        return "unknown"sv;
    }
}

/** @brief 列元数据(名称/类型/是否可空)。 */
struct TableColumnMeta {
    std::string Name;
    ETableColumnType Type{ETableColumnType::String};
    bool Nullable{false};
};

/**
 * @brief 单列数据(列式存储; 按列类型只使用对应向量)。
 * @note Present 大小 == 表行数; 1 = 有值。未使用向量的值无意义(恒空)。
 */
struct TableColumnData {
    std::vector<int64_t> Ints;     // Int32/Int64/Bool 列
    std::vector<double> Doubles;   // Float64 列
    std::vector<std::string> Strings;   // String 列
    std::vector<uint8_t> Present;  // 行存在位(1 = 有值)
};

/** @brief 一张数据表(列式中间表示)。 */
struct PICTOR_CORE_API TableData {
    std::string Name;                          // 表名(CSV = 文件主干名; XLSX = 工作表名)
    std::vector<TableColumnMeta> Columns;      // 列元数据(列序 = 存储序)
    std::vector<TableColumnData> ColumnData;   // 与 Columns 一一对应
    size_t RowCount{0};                        // 行数(数据行, 不含表头)
    uint32_t PrimaryColumn{0};                 // 主键列号(翻译产物恒为 0)

    /**
     * @brief 二进制负载 → TableData(全量界内校验; 损坏输入或不变量
     *        违反返回诊断)。
     */
    [[nodiscard]] static std::expected<TableData, std::string>
    deserialize(std::span<std::byte const> Bytes);
};

/**
 * @brief TableData → 二进制负载(确定性; 失败为不变量违反或引擎错误)。
 * @note 序列化布局(SerdeADT 对象, 字段序固定):
 *       { name:string, primaryColumn:int64, columns:[{name,type:int64,
 *         nullable:bool}], columnData:[{ints:binary, doubles:binary,
 *         strings:[string], present:binary}], rowCount:int64 }
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
serialize(TableData const& Table);

/** @brief 主键哈希索引(开放寻址; Slots 与 SlotRows 并行, 容量为 2 的幂)。 */
struct PICTOR_CORE_API TableHashIndex {
    std::vector<uint64_t> Slots;     // 键哈希(0 = 空槽)
    std::vector<uint32_t> SlotRows;  // 行号(与 Slots 一一对应)
};

/**
 * @brief 从表构建主键索引(拒绝空/重复主键; 重建前清空 Index)。
 * @param Table 已满足不变量且主键列为 Int32/Int64/String 的表
 * @param Index 输出索引(覆盖写入)
 * @return 失败诊断(含行号定位)
 */
[[nodiscard]] PICTOR_CORE_API std::expected<void, std::string>
buildIndex(TableData const& Table, TableHashIndex& Index);

/** @brief 按整数主键查行号(Int32/Int64 主键列); 未命中返回 nullopt。 */
[[nodiscard]] PICTOR_CORE_API std::optional<uint32_t>
findRow(TableData const& Table, TableHashIndex const& Index, int64_t Key) noexcept;

/** @brief 按字符串主键查行号(String 主键列); 未命中返回 nullopt。 */
[[nodiscard]] PICTOR_CORE_API std::optional<uint32_t>
findRow(TableData const& Table, TableHashIndex const& Index, std::string_view Key) noexcept;

/**
 * @brief 索引 → 二进制(两个二进制块; 确定性)。
 * @note 布局: { slots:binary(u64 小端), slotRows:binary(u32 小端) }
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
serializeIndex(TableHashIndex const& Index);

/** @brief 二进制 → 索引(全量界内校验; 损坏输入返回诊断)。 */
[[nodiscard]] PICTOR_CORE_API std::expected<TableHashIndex, std::string>
deserializeIndex(std::span<std::byte const> Bytes);

} // namespace infra::datatable
