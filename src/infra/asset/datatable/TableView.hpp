#pragma once
// ============================================================================
// TableView.hpp — 数据表查询视图(infra/asset/datatable 模块)
// ============================================================================
//
// [定位]
//   TableWorkbook 的只读查询入口: 构造时对指定 Sheet 构建主键哈希索引,
//   之后按主键 O(1) 查行、按列名查值(列名查找为线性扫描)。本视图不持有
//   数据 —— 底层 TableWorkbook 必须先于视图存活(悬垂 = 使用错误)。
//
// [错误模型]
//   from() 与 get() 经 std::expected<T, std::string> 报告; 错误消息带
//   表名/列名/行号三级定位。get<T> 的 T 限定为 {int32_t, int64_t, double,
//   bool, std::string}, 与列类型严格一一对应(Int32→int32_t, Int64→int64_t,
//   Float64→double, Bool→bool, String→std::string), 不匹配即错误。
//
// [线程契约] 构造后只读, 任意线程可并发查询。

#include <infra/asset/datatable/TableData.hpp>
#include <infra/asset/datatable/TableWorkbook.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace infra::datatable {

/** @brief 数据表只读查询视图(非持有; 工作簿须长于视图存活)。 */
class DataTableView {
public:
    /**
     * @brief 绑定工作簿的第 SheetIndex 张表并构建主键索引。
     * @param Workbook 底层工作簿(视图存续期间必须存活)
     * @param SheetIndex 表序号(0-based)
     * @return 绑定失败(序号越界/索引构建失败)诊断
     */
    [[nodiscard]] static std::expected<DataTableView, std::string>
    from(TableWorkbook const& Workbook, uint32_t SheetIndex)
    {
        if (SheetIndex >= Workbook.Sheets.size()) {
            return std::unexpected("DataTableView: sheet index " + std::to_string(SheetIndex)
                                   + " out of range [0, " + std::to_string(Workbook.Sheets.size())
                                   + ") in workbook '" + Workbook.Name + "'");
        }
        TableHashIndex Index;
        std::expected<void, std::string> Built = buildIndex(Workbook.Sheets[SheetIndex], Index);
        if (!Built) {
            return std::unexpected("DataTableView: " + Built.error());
        }
        return DataTableView{&Workbook, SheetIndex, std::move(Index)};
    }

    /** @brief 按整数主键查行号(Int32/Int64 主键列); 未命中返回 nullopt。 */
    [[nodiscard]] std::optional<uint32_t> findRow(int64_t Key) const noexcept
    {
        return infra::datatable::findRow(table(), Index, Key);
    }

    /** @brief 按字符串主键查行号(String 主键列); 未命中返回 nullopt。 */
    [[nodiscard]] std::optional<uint32_t> findRow(std::string_view Key) const noexcept
    {
        return infra::datatable::findRow(table(), Index, Key);
    }

    /**
     * @brief 取指定行/列的值(行界、列名、类型、空值四重校验)。
     * @tparam T 取值类型(int32_t/int64_t/double/bool/std::string)
     * @param Row 行号(0-based)
     * @param ColumnName 列名(区分大小写, 精确匹配)
     * @return 值; 失败诊断带表名/列名/行号定位
     */
    template <typename T>
    [[nodiscard]] std::expected<T, std::string> get(uint32_t Row,
                                                    std::string_view ColumnName) const
    {
        static_assert(std::is_same_v<T, int32_t> || std::is_same_v<T, int64_t>
                          || std::is_same_v<T, double> || std::is_same_v<T, bool>
                          || std::is_same_v<T, std::string>,
                      "DataTableView::get<T>: T must be int32_t, int64_t, double, bool or std::string");
        TableData const& Table = table();
        if (Row >= Table.RowCount) {
            return std::unexpected("DataTableView::get: row " + std::to_string(Row)
                                   + " out of range [0, " + std::to_string(Table.RowCount)
                                   + ") in table '" + Table.Name + "'");
        }
        size_t const Column = findColumn(Table, ColumnName);
        if (Column == Table.Columns.size()) {
            return std::unexpected("DataTableView::get: unknown column '"
                                   + std::string(ColumnName) + "' in table '" + Table.Name + "'");
        }
        TableColumnMeta const& Meta = Table.Columns[Column];
        TableColumnData const& Data = Table.ColumnData[Column];
        if (Data.Present[Row] == 0) {
            return std::unexpected("DataTableView::get: empty cell at row "
                                   + std::to_string(Row) + ", column '" + Meta.Name
                                   + "' in table '" + Table.Name + "'");
        }
        ETableColumnType const Expected = expectedType<T>();
        if (Meta.Type != Expected) {
            return std::unexpected("DataTableView::get: type mismatch on column '" + Meta.Name
                                   + "' in table '" + Table.Name + "': column is "
                                   + std::string(tableColumnTypeName(Meta.Type))
                                   + ", requested " + std::string(tableColumnTypeName(Expected)));
        }
        if constexpr (std::is_same_v<T, std::string>) {
            return Data.Strings[Row];
        } else if constexpr (std::is_same_v<T, double>) {
            return Data.Doubles[Row];
        } else if constexpr (std::is_same_v<T, bool>) {
            return Data.Ints[Row] != 0;
        } else if constexpr (std::is_same_v<T, int32_t>) {
            return static_cast<int32_t>(Data.Ints[Row]);
        } else {
            return Data.Ints[Row];
        }
    }

    /** @brief 行数(数据行)。 */
    [[nodiscard]] size_t rowCount() const noexcept { return table().RowCount; }

    /** @brief 全部列名(列序 = 存储序; 视图指向工作簿内字符串)。 */
    [[nodiscard]] std::vector<std::string_view> columnNames() const noexcept
    {
        TableData const& Table = table();
        std::vector<std::string_view> Names;
        Names.reserve(Table.Columns.size());
        for (TableColumnMeta const& Meta : Table.Columns) {
            Names.push_back(Meta.Name);
        }
        return Names;
    }

private:
    DataTableView(TableWorkbook const* Workbook, uint32_t SheetIndex, TableHashIndex Index)
        : Workbook(Workbook), SheetIndex(SheetIndex), Index(std::move(Index))
    {
    }

    [[nodiscard]] TableData const& table() const noexcept
    {
        return Workbook->Sheets[SheetIndex];
    }

    /** @brief 列名 → 列号(线性扫描; 未找到返回 Columns.size())。 */
    [[nodiscard]] static size_t findColumn(TableData const& Table, std::string_view Name) noexcept
    {
        for (size_t Column = 0; Column < Table.Columns.size(); ++Column) {
            if (Table.Columns[Column].Name == Name) {
                return Column;
            }
        }
        return Table.Columns.size();
    }

    /** @brief T → 对应列类型(编译期)。 */
    template <typename T>
    [[nodiscard]] static constexpr ETableColumnType expectedType() noexcept
    {
        if constexpr (std::is_same_v<T, int32_t>) {
            return ETableColumnType::Int32;
        } else if constexpr (std::is_same_v<T, int64_t>) {
            return ETableColumnType::Int64;
        } else if constexpr (std::is_same_v<T, double>) {
            return ETableColumnType::Float64;
        } else if constexpr (std::is_same_v<T, bool>) {
            return ETableColumnType::Bool;
        } else {
            return ETableColumnType::String;
        }
    }

    TableWorkbook const* Workbook{nullptr};
    uint32_t SheetIndex{0};
    TableHashIndex Index;
};

} // namespace infra::datatable
