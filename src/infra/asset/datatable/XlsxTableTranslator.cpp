// ============================================================================
// XlsxTableTranslator.cpp — XLSX → DataTable 翻译实现(infra/asset/datatable)
// ============================================================================
//
// 翻译器只拿到源字节(无路径), 而 OpenXLSX 的首选入口是文件路径:
// 字节先落为临时文件(工作区相对目录 datatable_import_tmp, 计数器命名),
// Doc.open(path) 解析, 作用域退出即删除(RAII)。注意: 本环境对 %TEMP% 的
// 文件创建受限(沙箱), 且 OpenXLSX 的 XLDocument::create 会在目标文件
// 同路径生成模板临时文件 —— 因此临时目录必须落在工作区相对路径。
// 所有 OpenXLSX 异常归一为 TranslateFailed。
//
// 列类型取自 XLValueType, 列内混合按确定性规则归并:
//   Integer+Float → Float64(整值转 double) | Bool+数值 → String
//   (字符串化) | 出现 String → String | 全空 → String(全空值)
// 空单元格 → Nullable(Present 位 = 0)。Error 单元格带引用直接失败。

#include <infra/asset/datatable/XlsxTableTranslator.hpp>

#include <infra/asset/datatable/TableData.hpp>
#include <infra/asset/datatable/TableWorkbook.hpp>

#include <OpenXLSX.hpp>

#include <atomic>
#include <charconv>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace infra::datatable {

namespace {

using infra::asset::EImportErrorCode;
using infra::asset::EImportStage;
using infra::asset::ImportError;

/** @brief 表列数上限(与 CSV 翻译器一致)。 */
constexpr size_t GsMaxTableColumns = 256;

/** @brief 临时文件命名计数器(翻译器可重入; 只影响临时文件名)。 */
std::atomic<uint64_t> GsTempSequence{0};

/** @brief 临时文件 RAII 清理(构造后任何路径退出都删除)。 */
class ScopedTempFile {
public:
    explicit ScopedTempFile(std::filesystem::path Path) : Path(std::move(Path)) {}
    ScopedTempFile(ScopedTempFile const&) = delete;
    ScopedTempFile& operator=(ScopedTempFile const&) = delete;
    ~ScopedTempFile()
    {
        std::error_code Ec;
        std::filesystem::remove(Path, Ec);
    }

private:
    std::filesystem::path Path;
};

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

/** @brief 单元格 → 字符串(混合列归并; double 用 to_chars 最短路, 确定性)。 */
std::string doStringify(OpenXLSX::XLCellValue const& Value)
{
    switch (Value.type()) {
    case OpenXLSX::XLValueType::String:
        return Value.get<std::string>();
    case OpenXLSX::XLValueType::Integer:
        return std::to_string(Value.get<int64_t>());
    case OpenXLSX::XLValueType::Float: {
        char Buffer[64];
        std::to_chars_result const Result =
            std::to_chars(Buffer, Buffer + sizeof(Buffer), Value.get<double>());
        return std::string(Buffer, Result.ptr);
    }
    case OpenXLSX::XLValueType::Boolean:
        return Value.get<bool>() ? std::string{"true"} : std::string{"false"};
    default:
        return {};
    }
}

/** @brief 单元格引用文本(错误定位用)。 */
std::string doCellReference(uint32_t Row, uint16_t Column)
{
    return OpenXLSX::XLCellReference{Row, Column}.address();
}

/** @brief 失败快捷构造(Translate 阶段)。 */
infra::asset::ImportError doFail(EImportErrorCode Code, std::string Message)
{
    return ImportError{ .Code = Code, .Stage = EImportStage::Translate, .Message = std::move(Message) };
}

} // namespace

bool XlsxTableTranslator::handles(infra::Url const& Source,
                                  std::span<std::byte const> HeadBytes) const noexcept
{
    (void)HeadBytes;   // XLSX = ZIP 容器, 魔数校验留给解析; 按扩展名认领
    std::string_view const Path = Source.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return false;
    }
    std::string_view const Ext = Path.substr(Dot + 1);
    return Ext.size() == 4
        && (Ext[0] == 'x' || Ext[0] == 'X')
        && (Ext[1] == 'l' || Ext[1] == 'L')
        && (Ext[2] == 's' || Ext[2] == 'S')
        && (Ext[3] == 'x' || Ext[3] == 'X');
}

std::expected<infra::asset::Asset, infra::asset::ImportError>
XlsxTableTranslator::translate(infra::Url Source, std::span<std::byte const> Bytes,
                               infra::asset::TranslateContext const& Context)
{
    if (Bytes.size() > Context.Limits.MaxSourceBytes) {
        return std::unexpected(doFail(EImportErrorCode::LimitExceeded,
            "xlsx.datatable: source size " + std::to_string(Bytes.size())
                + " exceeds MaxSourceBytes " + std::to_string(Context.Limits.MaxSourceBytes)));
    }
    if (Context.Stop.stop_requested()) {
        return std::unexpected(doFail(EImportErrorCode::Cancelled,
            "xlsx.datatable: cancelled before parsing"));
    }
    std::filesystem::path const TempDir =
        std::filesystem::path{"datatable_import_tmp"};
    std::error_code DirEc;
    std::filesystem::create_directories(TempDir, DirEc);
    std::filesystem::path const TempPath = TempDir
        / ("pictor-datatable-"
           + std::to_string(GsTempSequence.fetch_add(1, std::memory_order_relaxed))
           + ".xlsx");
    {
        std::ofstream Out{TempPath, std::ios::binary};
        if (!Out) {
            return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                "xlsx.datatable: cannot create temp file '" + TempPath.string() + "'"));
        }
        Out.write(reinterpret_cast<char const*>(Bytes.data()),
                  static_cast<std::streamsize>(Bytes.size()));
        Out.close();
        if (!Out) {
            return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                "xlsx.datatable: failed to write temp file '" + TempPath.string() + "'"));
        }
    }
    ScopedTempFile Guard{TempPath};

    TableWorkbook Workbook;
    Workbook.Name = doFileStem(Source.path());

    try {
        OpenXLSX::XLDocument Doc;
        Doc.open(TempPath.string());
        OpenXLSX::XLWorkbook Wb = Doc.workbook();   // worksheet() 为非 const 成员
        unsigned int const SheetCount = Wb.worksheetCount();
        for (unsigned int SheetIndex = 1; SheetIndex <= SheetCount; ++SheetIndex) {
            OpenXLSX::XLWorksheet const Ws = Wb.worksheet(static_cast<uint16_t>(SheetIndex));
            uint32_t const RowTotal = Ws.rowCount();
            uint16_t const ColumnTotal = Ws.columnCount();
            if (ColumnTotal > GsMaxTableColumns) {
                return std::unexpected(doFail(EImportErrorCode::LimitExceeded,
                    "xlsx.datatable: sheet '" + Ws.name() + "' column count "
                        + std::to_string(ColumnTotal) + " exceeds limit "
                        + std::to_string(GsMaxTableColumns)));
            }
            size_t const DataRows = RowTotal > 0 ? static_cast<size_t>(RowTotal - 1) : 0;
            if (DataRows > Context.Limits.MaxSceneObjects) {
                return std::unexpected(doFail(EImportErrorCode::LimitExceeded,
                    "xlsx.datatable: sheet '" + Ws.name() + "' row count "
                        + std::to_string(DataRows) + " exceeds MaxSceneObjects "
                        + std::to_string(Context.Limits.MaxSceneObjects)));
            }
            TableData Table;
            Table.Name = Ws.name();
            Table.PrimaryColumn = 0;
            if (ColumnTotal == 0) {
                Workbook.Sheets.push_back(std::move(Table));   // 空工作表 → 空表
                continue;
            }

            // ---- 表头(必须全部为非空字符串) ----
            for (uint16_t Column = 1; Column <= ColumnTotal; ++Column) {
                OpenXLSX::XLCellValue const Value = Ws.cell(1, Column).value();
                std::string const Reference = doCellReference(1, Column);
                if (Value.type() != OpenXLSX::XLValueType::String) {
                    return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                        "xlsx.datatable: header cell " + Reference
                            + " of sheet '" + Table.Name + "' is not a string"));
                }
                std::string const Name = Value.get<std::string>();
                if (Name.empty()) {
                    return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                        "xlsx.datatable: empty column name at header cell " + Reference
                            + " of sheet '" + Table.Name + "'"));
                }
                for (size_t Previous = 0; Previous + 1 < Column; ++Previous) {
                    if (Table.Columns[Previous].Name == Name) {
                        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                            "xlsx.datatable: duplicate column name '" + Name
                                + "' at columns " + std::to_string(Previous)
                                + " and " + std::to_string(Column - 1)
                                + " of sheet '" + Table.Name + "'"));
                    }
                }
                Table.Columns.push_back({Name, ETableColumnType::String, false});
            }

            // ---- 数据单元格(逐列收集 + 类型指纹) ----
            struct ColumnInfo {
                std::vector<OpenXLSX::XLCellValue> Values;
                bool HasInteger{false};
                bool HasFloat{false};
                bool HasBool{false};
                bool HasString{false};
                bool HasEmpty{false};
            };
            std::vector<ColumnInfo> Infos(ColumnTotal);
            for (uint32_t Row = 2; Row <= RowTotal; ++Row) {
                if ((Row & 1023u) == 0 && Context.Stop.stop_requested()) {
                    return std::unexpected(doFail(EImportErrorCode::Cancelled,
                        "xlsx.datatable: cancelled at sheet '" + Table.Name
                            + "', row " + std::to_string(Row)));
                }
                for (uint16_t Column = 1; Column <= ColumnTotal; ++Column) {
                    OpenXLSX::XLCellValue const Value = Ws.cell(Row, Column).value();
                    ColumnInfo& Info = Infos[Column - 1];
                    switch (Value.type()) {
                    case OpenXLSX::XLValueType::Empty:
                        Info.HasEmpty = true;
                        break;
                    case OpenXLSX::XLValueType::Integer:
                        Info.HasInteger = true;
                        break;
                    case OpenXLSX::XLValueType::Float:
                        Info.HasFloat = true;
                        break;
                    case OpenXLSX::XLValueType::Boolean:
                        Info.HasBool = true;
                        break;
                    case OpenXLSX::XLValueType::String:
                        Info.HasString = true;
                        break;
                    case OpenXLSX::XLValueType::Error:
                        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
                            "xlsx.datatable: cell " + doCellReference(Row, Column)
                                + " of sheet '" + Table.Name + "' contains an error value"));
                    }
                    Info.Values.push_back(Value);
                }
            }

            // ---- 类型归并 + 列式落盘 ----
            Table.RowCount = DataRows;
            Table.ColumnData.resize(ColumnTotal);
            for (size_t Column = 0; Column < ColumnTotal; ++Column) {
                ColumnInfo const& Info = Infos[Column];
                ETableColumnType Type = ETableColumnType::String;
                if (!Info.HasInteger && !Info.HasFloat && !Info.HasBool && !Info.HasString) {
                    Type = ETableColumnType::String;                    // 全空列
                } else if (Info.HasString) {
                    Type = ETableColumnType::String;                    // 含文本 → 字符串化
                } else if (Info.HasBool && (Info.HasInteger || Info.HasFloat)) {
                    Type = ETableColumnType::String;                    // Bool+数值 → 字符串化
                } else if (Info.HasBool) {
                    Type = ETableColumnType::Bool;
                } else if (Info.HasFloat) {
                    Type = ETableColumnType::Float64;                   // Integer+Float → Float64
                } else {
                    Type = ETableColumnType::Int64;
                }
                Table.Columns[Column].Type = Type;
                Table.Columns[Column].Nullable = Info.HasEmpty;

                TableColumnData& Data = Table.ColumnData[Column];
                Data.Present.resize(DataRows);
                switch (Type) {
                case ETableColumnType::Int64:
                    Data.Ints.resize(DataRows);
                    for (size_t Row = 0; Row < DataRows; ++Row) {
                        if (Info.Values[Row].type() != OpenXLSX::XLValueType::Empty) {
                            Data.Present[Row] = 1;
                            Data.Ints[Row] = Info.Values[Row].get<int64_t>();
                        }
                    }
                    break;
                case ETableColumnType::Float64:
                    Data.Doubles.resize(DataRows);
                    for (size_t Row = 0; Row < DataRows; ++Row) {
                        if (Info.Values[Row].type() != OpenXLSX::XLValueType::Empty) {
                            Data.Present[Row] = 1;
                            Data.Doubles[Row] = Info.Values[Row].get<double>();
                        }
                    }
                    break;
                case ETableColumnType::Bool:
                    Data.Ints.resize(DataRows);
                    for (size_t Row = 0; Row < DataRows; ++Row) {
                        if (Info.Values[Row].type() != OpenXLSX::XLValueType::Empty) {
                            Data.Present[Row] = 1;
                            Data.Ints[Row] = Info.Values[Row].get<bool>() ? 1 : 0;
                        }
                    }
                    break;
                default:
                    Data.Strings.resize(DataRows);
                    for (size_t Row = 0; Row < DataRows; ++Row) {
                        if (Info.Values[Row].type() != OpenXLSX::XLValueType::Empty) {
                            Data.Present[Row] = 1;
                            Data.Strings[Row] = doStringify(Info.Values[Row]);
                        }
                    }
                    break;
                }
            }
            Workbook.Sheets.push_back(std::move(Table));
        }
    } catch (OpenXLSX::XLException const& E) {
        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
            std::string("xlsx.datatable: ") + E.what()));
    } catch (std::exception const& E) {
        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
            std::string("xlsx.datatable: ") + E.what()));
    }

    // ---- 工作簿负载 + 资产信封 ----
    std::expected<std::vector<std::byte>, std::string> Serialized = serialize(Workbook);
    if (!Serialized) {
        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
            "xlsx.datatable: serialize workbook failed: " + Serialized.error()));
    }
    infra::asset::Asset Result{std::move(Source), infra::asset::EAssetType::DataTable};
    std::expected<void, std::string> Loaded = Result.finishLoad(std::move(*Serialized));
    if (!Loaded) {
        return std::unexpected(doFail(EImportErrorCode::TranslateFailed,
            "xlsx.datatable: finishLoad failed: " + Loaded.error()));
    }
    Context.Diagnostics.push_back("xlsx.datatable: " + std::to_string(Workbook.Sheets.size())
                                  + " sheets, " + std::to_string(Workbook.Sheets.empty()
                                      ? 0 : Workbook.Sheets[0].RowCount)
                                  + " rows in first sheet");
    return Result;
}

} // namespace infra::datatable
