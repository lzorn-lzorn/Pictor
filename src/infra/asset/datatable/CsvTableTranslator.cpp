// ============================================================================
// CsvTableTranslator.cpp — CSV → DataTable 翻译实现(infra/asset/datatable)
// ============================================================================
//
// 解析走 csv-parser 的流式入口(std::stringstream + CSVFormat): 显式
// delimiter(','), variable_columns(KEEP) 保留宽窄不齐的行以便报错,
// no_header() 由本翻译器自行解释首行。空单元格判定用 CSVField::is_null()
// (空串或纯空白), 值取原始文本 get_sv() 自行严格解析 —— 类型推断不依赖
// 第三方分类(确定性)。
//
// 类型推断(逐列、全行):
//   ① 无空单元格 且 全部严格 int64    → Int64
//   ② 否则 全部非空严格 double        → Float64
//   ③ 否则                            → String
// 出现空单元格 → Nullable = true(Present 位 = 0)。主键列 = 列 0。

#include <infra/asset/datatable/CsvTableTranslator.hpp>

#include <infra/asset/datatable/TableData.hpp>
#include <infra/asset/datatable/TableWorkbook.hpp>

#include <csv.hpp>

#include <charconv>
#include <exception>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace infra::datatable {

namespace {

using infra::asset::EImportErrorCode;
using infra::asset::EImportStage;
using infra::asset::ImportError;

/** @brief CSV 列数上限(翻译器常量; 与 Xlsx 翻译器一致)。 */
constexpr size_t GsMaxTableColumns = 256;

/** @brief 严格 int64 解析(允许前导 '-', 拒绝空白/'+'/指数/空串)。 */
bool doParseInt64(std::string_view Text, int64_t& Out) noexcept
{
    if (Text.empty()) {
        return false;
    }
    std::from_chars_result const Result =
        std::from_chars(Text.data(), Text.data() + Text.size(), Out);
    return Result.ec == std::errc{} && Result.ptr == Text.data() + Text.size();
}

/** @brief 严格 double 解析(拒绝空白/尾随字符/空串; 允许指数)。 */
bool doParseDouble(std::string_view Text, double& Out) noexcept
{
    if (Text.empty()) {
        return false;
    }
    std::from_chars_result const Result =
        std::from_chars(Text.data(), Text.data() + Text.size(), Out,
                        std::chars_format::general);
    return Result.ec == std::errc{} && Result.ptr == Text.data() + Text.size();
}

/** @brief 从 Url 路径取文件主干名(空主干退化为 "Sheet1")。 */
std::string doFileStem(std::string_view Path)
{
    size_t const Slash = Path.find_last_of('/');
    std::string_view const FileName =
        Slash == std::string_view::npos ? Path : Path.substr(Slash + 1);
    size_t const Dot = FileName.find_last_of('.');
    std::string_view const Stem =
        Dot == std::string_view::npos ? FileName : FileName.substr(0, Dot);
    return Stem.empty() ? std::string{"Sheet1"} : std::string{Stem};
}

/** @brief 失败快捷构造(Translate 阶段)。 */
infra::asset::ImportError doFail(EImportErrorCode Code, std::string Message)
{
    return ImportError{ .Code = Code, .Stage = EImportStage::Translate, .Message = std::move(Message) };
}

} // namespace

bool CsvTableTranslator::handles(infra::Url const& Source,
                                 std::span<std::byte const> HeadBytes) const noexcept
{
    (void)HeadBytes;   // CSV 无可靠魔数, 按扩展名认领
    std::string_view const Path = Source.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return false;
    }
    std::string_view const Ext = Path.substr(Dot + 1);
    return Ext.size() == 3
        && (Ext[0] == 'c' || Ext[0] == 'C')
        && (Ext[1] == 's' || Ext[1] == 'S')
        && (Ext[2] == 'v' || Ext[2] == 'V');
}

std::expected<infra::asset::Asset, infra::asset::ImportError>
CsvTableTranslator::translate(infra::Url Source, std::span<std::byte const> Bytes,
                              infra::asset::TranslateContext const& Context)
{
    if (Bytes.size() > Context.Limits.MaxSourceBytes) {
        return std::unexpected(doFail(EImportErrorCode::LimitExceeded,
            "csv.datatable: source size " + std::to_string(Bytes.size())
                + " exceeds MaxSourceBytes " + std::to_string(Context.Limits.MaxSourceBytes)));
    }
    if (Context.Stop.stop_requested()) {
        return std::unexpected(doFail(EImportErrorCode::Cancelled,
            "csv.datatable: cancelled before parsing"));
    }
    std::string_view Text(reinterpret_cast<char const*>(Bytes.data()), Bytes.size());
    if (Text.starts_with("\xEF\xBB\xBF")) {
        Text.remove_prefix(3);   // UTF-8 BOM(Windows 编辑器常见)
    }

    TableData Table;
    Table.Name = doFileStem(Source.path());
    Table.PrimaryColumn = 0;

    // 逐列原始单元格文本与存在位(推断/落盘共用; 声明于 try 外以跨作用域)
    std::vector<std::vector<std::string>> Cells;
    std::vector<std::vector<uint8_t>> PresentCols;

    try {
        std::stringstream Stream{std::string{Text}};
        csv::CSVFormat Format;
        Format.delimiter(',').variable_columns(csv::VariableColumnPolicy::KEEP).no_header();
        csv::CSVReader Reader{Stream, Format};

        csv::CSVRow HeaderRow;
        if (!Reader.read_row(HeaderRow)) {
            return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                "csv.datatable: empty CSV (no header row)"));
        }
        size_t const ColumnCount = HeaderRow.size();
        if (ColumnCount == 0) {
            return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                "csv.datatable: header row has no columns"));
        }
        if (ColumnCount > GsMaxTableColumns) {
            return std::unexpected(doFail(EImportErrorCode::LimitExceeded,
                "csv.datatable: column count " + std::to_string(ColumnCount)
                    + " exceeds limit " + std::to_string(GsMaxTableColumns)));
        }
        Table.Columns.reserve(ColumnCount);
        for (size_t Column = 0; Column < ColumnCount; ++Column) {
            std::string const Name{HeaderRow[Column].get_sv()};
            if (Name.empty()) {
                return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                    "csv.datatable: empty column name at column " + std::to_string(Column)));
            }
            for (size_t Previous = 0; Previous < Column; ++Previous) {
                if (Table.Columns[Previous].Name == Name) {
                    return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                        "csv.datatable: duplicate column name '" + Name + "' at columns "
                            + std::to_string(Previous) + " and " + std::to_string(Column)));
                }
            }
            Table.Columns.push_back({Name, ETableColumnType::String, false});
        }
        Cells.resize(ColumnCount);
        PresentCols.resize(ColumnCount);

        uint64_t RecordIndex = 1;   // 表头 = 记录 1(引号内换行使物理行号无意义)
        for (csv::CSVRow Row; Reader.read_row(Row);) {
            ++RecordIndex;
            if (Context.Stop.stop_requested()) {
                return std::unexpected(doFail(EImportErrorCode::Cancelled,
                    "csv.datatable: cancelled at record " + std::to_string(RecordIndex)));
            }
            if (Row.size() != ColumnCount) {
                return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                    "csv.datatable: record " + std::to_string(RecordIndex) + " has "
                        + std::to_string(Row.size()) + " fields, expected "
                        + std::to_string(ColumnCount)));
            }
            if (Table.RowCount >= Context.Limits.MaxSceneObjects) {
                return std::unexpected(doFail(EImportErrorCode::LimitExceeded,
                    "csv.datatable: row count exceeds MaxSceneObjects "
                        + std::to_string(Context.Limits.MaxSceneObjects)));
            }
            for (size_t Column = 0; Column < ColumnCount; ++Column) {
                Cells[Column].push_back(std::string{Row[Column].get_sv()});
                PresentCols[Column].push_back(Row[Column].is_null() ? 0 : 1);
            }
            ++Table.RowCount;
        }
    } catch (std::exception const& E) {
        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
            std::string("csv.datatable: parse failed: ") + E.what()));
    }

    // ---- 逐列类型推断(全行) ----
    size_t const ColumnCount = Table.Columns.size();
    for (size_t Column = 0; Column < ColumnCount; ++Column) {
        bool HasEmpty = false;
        bool AnyNonEmpty = false;
        bool AllInt = true;
        bool AllDouble = true;
        for (size_t Row = 0; Row < Table.RowCount; ++Row) {
            if (PresentCols[Column][Row] == 0) {
                HasEmpty = true;
                continue;
            }
            AnyNonEmpty = true;
            std::string_view const CellText = Cells[Column][Row];
            if (AllInt) {
                int64_t Value = 0;
                if (!doParseInt64(CellText, Value)) {
                    AllInt = false;
                }
            }
            if (AllDouble) {
                double Value = 0;
                if (!doParseDouble(CellText, Value)) {
                    AllDouble = false;
                }
            }
        }
        if (AnyNonEmpty && AllInt && !HasEmpty) {
            Table.Columns[Column].Type = ETableColumnType::Int64;
        } else if (AnyNonEmpty && AllDouble) {
            Table.Columns[Column].Type = ETableColumnType::Float64;
        } else {
            Table.Columns[Column].Type = ETableColumnType::String;
        }
        Table.Columns[Column].Nullable = HasEmpty;
    }

    // ---- 落列式存储 ----
    Table.ColumnData.resize(ColumnCount);
    for (size_t Column = 0; Column < ColumnCount; ++Column) {
        TableColumnData& Data = Table.ColumnData[Column];
        Data.Present = std::move(PresentCols[Column]);
        switch (Table.Columns[Column].Type) {
        case ETableColumnType::Int64:
            Data.Ints.resize(Table.RowCount);
            for (size_t Row = 0; Row < Table.RowCount; ++Row) {
                if (Data.Present[Row] != 0) {
                    doParseInt64(Cells[Column][Row], Data.Ints[Row]);
                }
            }
            break;
        case ETableColumnType::Float64:
            Data.Doubles.resize(Table.RowCount);
            for (size_t Row = 0; Row < Table.RowCount; ++Row) {
                if (Data.Present[Row] != 0) {
                    doParseDouble(Cells[Column][Row], Data.Doubles[Row]);
                }
            }
            break;
        default:
            Data.Strings = std::move(Cells[Column]);
            break;
        }
    }

    // ---- 工作簿负载 + 资产信封 ----
    TableWorkbook Workbook;
    Workbook.Name = Table.Name;
    Workbook.Sheets.push_back(std::move(Table));
    std::expected<std::vector<std::byte>, std::string> Serialized = serialize(Workbook);
    if (!Serialized) {
        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
            "csv.datatable: serialize workbook failed: " + Serialized.error()));
    }
    infra::asset::Asset Result{std::move(Source), infra::asset::EAssetType::DataTable};
    std::expected<void, std::string> Loaded = Result.finishLoad(std::move(*Serialized));
    if (!Loaded) {
        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
            "csv.datatable: finishLoad failed: " + Loaded.error()));
    }
    Context.Diagnostics.push_back("csv.datatable: " + std::to_string(Workbook.Sheets[0].RowCount)
                                  + " rows x " + std::to_string(ColumnCount) + " columns");
    return Result;
}

} // namespace infra::datatable
