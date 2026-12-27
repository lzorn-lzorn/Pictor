#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// TableWorkbook.hpp — 数据表工作簿(infra/asset/datatable 模块)
// ============================================================================
//
// [定位]
//   DataTable 资产(单资产负载)的顶层对象: 一个工作簿含多张表
//   (多工作表 Excel = 一个工作簿资产内的多个 Sheet; CSV = 单 Sheet)。
//   负载二进制 = { name:string, sheets:[TableData 序列化对象] }, 与
//   TableData 共用 infra::serde 二进制后端, 字节级确定性。
//
// [线程契约] 纯数据 + 值返回, 任意线程可并发调用。

#include <infra/asset/datatable/TableData.hpp>

#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::datatable {

/** @brief 数据表工作簿(DataTable 资产的单资产负载)。 */
struct PICTOR_CORE_API TableWorkbook {
    std::string Name;                 // 工作簿名(源文件主干名)
    std::vector<TableData> Sheets;    // 表集合(表序 = 源内顺序)

    /**
     * @brief 二进制负载 → TableWorkbook(全量界内校验; 损坏输入返回诊断)。
     */
    [[nodiscard]] static std::expected<TableWorkbook, std::string>
    deserialize(std::span<std::byte const> Bytes);
};

/**
 * @brief TableWorkbook → 二进制负载(确定性)。
 * @note 布局: { name:string, sheets:[<TableData 对象>...] }(字段序固定)。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
serialize(TableWorkbook const& Workbook);

} // namespace infra::datatable
