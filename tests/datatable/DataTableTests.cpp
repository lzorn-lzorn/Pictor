// DataTableTests.cpp — infra/asset/datatable 模块契约测试.
//
// 覆盖: TableData/TableWorkbook 序列化往返(值/存在位/可空元数据) /
// 主键哈希索引(构建/查行/重复键与空键拒绝/索引序列化往返) / CSV 翻译
// (RFC4180 引号内逗号与换行、空单元格、逐列类型推断、行宽不齐拒绝) /
// XLSX 程序化创建→字节→翻译往返(Int/Float/Bool/String/Empty 单元格) /
// DataTable 资产 codec 往返 / TableView 查询与错误定位。

#include "TestHarness.hpp"

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/asset/datatable/AssetBinding.hpp>
#include <infra/asset/datatable/CsvTableTranslator.hpp>
#include <infra/asset/datatable/TableData.hpp>
#include <infra/asset/datatable/TableView.hpp>
#include <infra/asset/datatable/TableWorkbook.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/common/Url.hpp>
#ifndef INFRA_DATATABLE_NO_OPENXLSX
#    include <infra/asset/datatable/XlsxTableTranslator.hpp>
#    include <OpenXLSX.hpp>
#endif

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using infra::asset::Asset;
using infra::asset::AssetCodecRegistry;
using infra::asset::EAssetType;
using infra::asset::EImportErrorCode;
using infra::asset::EImportStage;
using infra::asset::ImportError;
using infra::asset::TranslateContext;
using infra::asset::TranslatorRegistry;
using infra::datatable::DataTableView;
using infra::datatable::ETableColumnType;
using infra::datatable::TableColumnData;
using infra::datatable::TableData;
using infra::datatable::TableHashIndex;
using infra::datatable::TableWorkbook;
using infra::datatable::deserializeIndex;

namespace {

/** @brief 便捷: 注册集成并组装最小翻译上下文(绕过 ImportService)。 */
struct DatatableFixture {
    TranslatorRegistry Translators;
    infra::asset::ResourceLimits Limits{};
    infra::asset::ImportSettings Settings{};
    std::vector<std::string> Diagnostics;

    DatatableFixture()
    {
        infra::datatable::registerAssetIntegration(Translators, AssetCodecRegistry::instance());
    }

    std::expected<Asset, ImportError> translate(std::span<std::byte const> Bytes,
                                                std::string_view Name)
    {
        Diagnostics.clear();
        infra::Url const Source = infra::Url::parse(Name);
        infra::asset::ITranslator* const Translator = Translators.findFor(Source, Bytes.first(0));
        if (!Translator) {
            return std::unexpected(infra::asset::ImportError{ .Code = EImportErrorCode::NoTranslator, .Stage = EImportStage::Probe, .Message = "no translator" });
        }
        TranslateContext Context{Settings, Limits, {}, Diagnostics};
        return Translator->translate(Source, Bytes, Context);
    }

    std::expected<Asset, ImportError> translateText(std::string_view Text, std::string_view Name)
    {
        return translate(std::span<std::byte const>(
                             reinterpret_cast<std::byte const*>(Text.data()), Text.size()),
                         Name);
    }
};

/** @brief 深比较两张表(名称/列元数据/各向量/存在位)。 */
void doCheckDeepEqual(TableData const& Left, TableData const& Right)
{
    CHECK_EQ(Left.Name, Right.Name);
    CHECK_EQ(Left.RowCount, Right.RowCount);
    CHECK_EQ(Left.PrimaryColumn, Right.PrimaryColumn);
    REQUIRE(Left.Columns.size() == Right.Columns.size());
    REQUIRE(Left.ColumnData.size() == Right.ColumnData.size());
    for (size_t Column = 0; Column < Left.Columns.size(); ++Column) {
        CHECK_EQ(Left.Columns[Column].Name, Right.Columns[Column].Name);
        CHECK_EQ(Left.Columns[Column].Type, Right.Columns[Column].Type);
        CHECK_EQ(Left.Columns[Column].Nullable, Right.Columns[Column].Nullable);
        CHECK(Left.ColumnData[Column].Ints == Right.ColumnData[Column].Ints);
        CHECK(Left.ColumnData[Column].Doubles == Right.ColumnData[Column].Doubles);
        CHECK(Left.ColumnData[Column].Strings == Right.ColumnData[Column].Strings);
        CHECK(Left.ColumnData[Column].Present == Right.ColumnData[Column].Present);
    }
}

/** @brief 手造三列表(id Int64 / score Float64 / note String / extra 可空 String)。 */
TableData doMakeSampleTable()
{
    TableData Table;
    Table.Name = "sample";
    Table.PrimaryColumn = 0;
    Table.Columns = {
        {"id", ETableColumnType::Int64, false},
        {"score", ETableColumnType::Float64, false},
        {"note", ETableColumnType::String, false},
        {"extra", ETableColumnType::String, true},
    };
    Table.ColumnData.resize(4);
    Table.ColumnData[0].Ints = {1, 2, 3};
    Table.ColumnData[1].Doubles = {1.5, 2.5, 3.75};
    Table.ColumnData[2].Strings = {"alpha", "beta", "gamma"};
    Table.ColumnData[3].Strings = {"x", "", "z"};
    Table.RowCount = 3;
    for (TableColumnData& Data : Table.ColumnData) {
        Data.Present = {1, 1, 1};
    }
    Table.ColumnData[3].Present[1] = 0;   // extra 第二行为空
    return Table;
}

} // namespace

// ============================ 序列化往返 =====================================

TEST_CASE(TableDataSerializeRoundTrip)
{
    TableData const Original = doMakeSampleTable();
    std::expected<std::vector<std::byte>, std::string> Bytes = serialize(Original);
    REQUIRE(Bytes.has_value());
    std::expected<TableData, std::string> Restored = TableData::deserialize(*Bytes);
    REQUIRE(Restored.has_value());
    doCheckDeepEqual(Original, *Restored);
}

TEST_CASE(TableWorkbookSerializeRoundTrip)
{
    TableWorkbook Original;
    Original.Name = "wb";
    Original.Sheets.push_back(doMakeSampleTable());
    Original.Sheets.push_back(TableData{});   // 空表(0 列 0 行)亦须往返
    Original.Sheets[1].Name = "empty";
    std::expected<std::vector<std::byte>, std::string> Bytes = serialize(Original);
    REQUIRE(Bytes.has_value());
    std::expected<TableWorkbook, std::string> Restored = TableWorkbook::deserialize(*Bytes);
    REQUIRE(Restored.has_value());
    CHECK_EQ(Restored->Name, std::string{"wb"});
    REQUIRE(Restored->Sheets.size() == 2u);
    doCheckDeepEqual(Original.Sheets[0], Restored->Sheets[0]);
    CHECK_EQ(Restored->Sheets[1].Name, std::string{"empty"});
    CHECK_EQ(Restored->Sheets[1].RowCount, 0u);
    CHECK_EQ(Restored->Sheets[1].Columns.size(), 0u);
}

// ============================ 主键哈希索引 ===================================

TEST_CASE(TableHashIndexIntAndStringKeys)
{
    TableData Table = doMakeSampleTable();
    TableHashIndex Index;
    std::expected<void, std::string> Built = buildIndex(Table, Index);
    REQUIRE(Built.has_value());
    CHECK(findRow(Table, Index, int64_t{1}) == std::optional<uint32_t>{0});
    CHECK(findRow(Table, Index, int64_t{3}) == std::optional<uint32_t>{2});
    CHECK(!findRow(Table, Index, int64_t{42}).has_value());
    CHECK(!findRow(Table, Index, std::string_view{"alpha"}).has_value());   // 键类型不符

    TableData Strings;
    Strings.Name = "names";
    Strings.PrimaryColumn = 0;
    Strings.Columns = {{"key", ETableColumnType::String, false},
                       {"value", ETableColumnType::Int64, false}};
    Strings.ColumnData.resize(2);
    Strings.ColumnData[0].Strings = {"alpha", "beta", "gamma"};
    Strings.ColumnData[1].Ints = {10, 20, 30};
    Strings.RowCount = 3;
    Strings.ColumnData[0].Present = {1, 1, 1};
    Strings.ColumnData[1].Present = {1, 1, 1};
    TableHashIndex StringIndex;
    REQUIRE(buildIndex(Strings, StringIndex).has_value());
    CHECK(findRow(Strings, StringIndex, std::string_view{"beta"})
          == std::optional<uint32_t>{1});
    CHECK(!findRow(Strings, StringIndex, std::string_view{"delta"}).has_value());
    CHECK(!findRow(Strings, StringIndex, int64_t{10}).has_value());   // 键类型不符
}

TEST_CASE(TableHashIndexRejectsBadKeys)
{
    TableData Table = doMakeSampleTable();

    TableData Duplicate = Table;
    Duplicate.ColumnData[0].Ints[2] = 1;   // 与行 0 主键重复
    TableHashIndex DuplicateIndex;
    std::expected<void, std::string> DupBuilt = buildIndex(Duplicate, DuplicateIndex);
    REQUIRE(!DupBuilt.has_value());
    CHECK(DupBuilt.error().find("duplicate") != std::string::npos);

    TableData EmptyKey = Table;
    EmptyKey.ColumnData[0].Present[1] = 0;   // 行 1 主键为空
    TableHashIndex EmptyKeyIndex;
    std::expected<void, std::string> EmptyBuilt = buildIndex(EmptyKey, EmptyKeyIndex);
    REQUIRE(!EmptyBuilt.has_value());
    CHECK(EmptyBuilt.error().find("empty primary key") != std::string::npos);

    TableData BadType = Table;
    BadType.PrimaryColumn = 1;   // Float64 不能做主键
    TableHashIndex BadTypeIndex;
    REQUIRE(!buildIndex(BadType, BadTypeIndex).has_value());
}

TEST_CASE(TableHashIndexSerializeRoundTrip)
{
    TableData Table = doMakeSampleTable();
    TableHashIndex Index;
    REQUIRE(buildIndex(Table, Index).has_value());
    std::expected<std::vector<std::byte>, std::string> Bytes = serializeIndex(Index);
    REQUIRE(Bytes.has_value());
    std::expected<TableHashIndex, std::string> Restored = deserializeIndex(*Bytes);
    REQUIRE(Restored.has_value());
    CHECK(Restored->Slots == Index.Slots);
    CHECK(Restored->SlotRows == Index.SlotRows);
    CHECK(findRow(Table, *Restored, int64_t{2}) == std::optional<uint32_t>{1});
    CHECK(findRow(Table, *Restored, int64_t{3}) == std::optional<uint32_t>{2});
    CHECK(!findRow(Table, *Restored, int64_t{7}).has_value());
}

// ============================ CSV 翻译 =======================================

TEST_CASE(CsvTranslateQuotedAndEmptyCells)
{
    char const* Text =
        "id,score,note,extra\n"
        "1,1.5,\"hello, world\",x\n"
        "2,2.5,\"line1\nline2\",\n"
        "3,3.75,plain,y\n";
    DatatableFixture Fixture;
    std::expected<Asset, ImportError> Result = Fixture.translateText(Text, "items.csv");
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->type(), EAssetType::DataTable);
    TableWorkbook const* Workbook = Result->as<TableWorkbook>();
    REQUIRE(Workbook != nullptr);
    CHECK_EQ(Workbook->Name, std::string{"items"});
    REQUIRE(Workbook->Sheets.size() == 1u);
    TableData const& Sheet = Workbook->Sheets[0];
    CHECK_EQ(Sheet.Name, std::string{"items"});
    CHECK_EQ(Sheet.RowCount, 3u);
    CHECK_EQ(Sheet.PrimaryColumn, 0u);
    REQUIRE(Sheet.Columns.size() == 4u);
    CHECK_EQ(Sheet.Columns[0].Type, ETableColumnType::Int64);
    CHECK(!Sheet.Columns[0].Nullable);
    CHECK_EQ(Sheet.Columns[1].Type, ETableColumnType::Float64);
    CHECK(!Sheet.Columns[1].Nullable);
    CHECK_EQ(Sheet.Columns[2].Type, ETableColumnType::String);
    CHECK(!Sheet.Columns[2].Nullable);
    CHECK_EQ(Sheet.Columns[3].Type, ETableColumnType::String);
    CHECK(Sheet.Columns[3].Nullable);
    // 期望值先落本地变量: CHECK 宏参数内的大括号列表逗号会被预处理器拆散
    std::vector<int64_t> const ExpectedIds{1, 2, 3};
    std::vector<double> const ExpectedScores{1.5, 2.5, 3.75};
    std::vector<std::string> const ExpectedNotes{"hello, world", "line1\nline2", "plain"};
    std::vector<std::string> const ExpectedExtras{"x", "", "y"};
    std::vector<uint8_t> const ExpectedExtraPresent{1, 0, 1};
    CHECK(Sheet.ColumnData[0].Ints == ExpectedIds);
    CHECK(Sheet.ColumnData[1].Doubles == ExpectedScores);
    CHECK(Sheet.ColumnData[2].Strings == ExpectedNotes);
    CHECK(Sheet.ColumnData[3].Strings == ExpectedExtras);
    CHECK(Sheet.ColumnData[3].Present == ExpectedExtraPresent);

    // TableView 查询 + 错误定位
    // 注意: CHECK 宏以 auto const& 绑定参数, 对临时 expected 解引用会产生
    // 悬垂引用(临时对象在初始化表达式末尾销毁), 故先落命名局部变量.
    std::expected<DataTableView, std::string> View = DataTableView::from(*Workbook, 0);
    REQUIRE(View.has_value());
    CHECK_EQ(View->rowCount(), 3u);
    CHECK(View->findRow(int64_t{2}) == std::optional<uint32_t>{1});
    CHECK_EQ(View->columnNames().size(), 4u);
    std::expected<double, std::string> const Score = View->get<double>(0, "score");
    REQUIRE(Score.has_value());
    CHECK_EQ(*Score, 1.5);
    std::expected<std::string, std::string> const Note = View->get<std::string>(1, "note");
    REQUIRE(Note.has_value());
    CHECK_EQ(*Note, std::string{"line1\nline2"});
    REQUIRE(!View->get<std::string>(1, "extra").has_value());   // 空单元格
    REQUIRE(!View->get<int64_t>(0, "score").has_value());       // 类型不符
    REQUIRE(!View->get<int64_t>(0, "nope").has_value());        // 未知列
    REQUIRE(!View->get<int64_t>(99, "id").has_value());         // 行越界
    CHECK(View->get<int64_t>(0, "score").error().find("type mismatch")
          != std::string::npos);
}

TEST_CASE(CsvColumnTypeInference)
{
    DatatableFixture Fixture;

    std::expected<Asset, ImportError> IntResult = Fixture.translateText("n\n1\n2\n3\n", "i.csv");
    REQUIRE(IntResult.has_value());
    TableWorkbook const* IntWb = IntResult->as<TableWorkbook>();
    REQUIRE(IntWb != nullptr);
    CHECK_EQ(IntWb->Sheets[0].Columns[0].Type, ETableColumnType::Int64);
    CHECK(!IntWb->Sheets[0].Columns[0].Nullable);
    std::vector<int64_t> const ExpectedInts{1, 2, 3};
    CHECK(IntWb->Sheets[0].ColumnData[0].Ints == ExpectedInts);

    std::expected<Asset, ImportError> FloatResult =
        Fixture.translateText("n\n1.5\n2\n", "f.csv");
    REQUIRE(FloatResult.has_value());
    TableWorkbook const* FloatWb = FloatResult->as<TableWorkbook>();
    REQUIRE(FloatWb != nullptr);
    CHECK_EQ(FloatWb->Sheets[0].Columns[0].Type, ETableColumnType::Float64);
    std::vector<double> const ExpectedDoubles{1.5, 2.0};
    CHECK(FloatWb->Sheets[0].ColumnData[0].Doubles == ExpectedDoubles);

    std::expected<Asset, ImportError> StringResult =
        Fixture.translateText("n\na\n2\n", "s.csv");
    REQUIRE(StringResult.has_value());
    TableWorkbook const* StringWb = StringResult->as<TableWorkbook>();
    REQUIRE(StringWb != nullptr);
    CHECK_EQ(StringWb->Sheets[0].Columns[0].Type, ETableColumnType::String);
    std::vector<std::string> const ExpectedStrings{"a", "2"};
    CHECK(StringWb->Sheets[0].ColumnData[0].Strings == ExpectedStrings);
}

TEST_CASE(CsvRaggedRowRejected)
{
    DatatableFixture Fixture;
    std::expected<Asset, ImportError> Result =
        Fixture.translateText("a,b\n1,2\n3\n", "ragged.csv");
    REQUIRE(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::TranslateFailed);
    CHECK_EQ(Result.error().Stage, EImportStage::Translate);
    CHECK(Result.error().Message.find("record 3") != std::string::npos);
}

// ============================ XLSX 翻译 ======================================

#ifndef INFRA_DATATABLE_NO_OPENXLSX
TEST_CASE(XlsxRoundTripThroughTranslator)
{
    namespace Fs = std::filesystem;
    static std::atomic<uint64_t> TempCounter{0};
    // 本环境对 %TEMP% 的文件创建受限(沙箱); OpenXLSX 的 XLDocument::create
    // 会在目标文件同路径生成模板临时文件, 故必须用工作区相对目录
    // (与 tests/asset 的 asset_tests_tmp 同惯例)。
    Fs::path const TempDir = Fs::path{"datatable_tests_tmp"};
    Fs::create_directories(TempDir);
    Fs::path const TempPath = TempDir
        / ("pictor-datatable-test-" + std::to_string(TempCounter.fetch_add(1)) + ".xlsx");
    {
        OpenXLSX::XLDocument Doc;
        Doc.create(TempPath.string(), OpenXLSX::XLForceOverwrite);
        OpenXLSX::XLWorksheet Ws = Doc.workbook().worksheet(1);
        Ws.cell(1, 1).value() = std::string{"id"};
        Ws.cell(1, 2).value() = std::string{"score"};
        Ws.cell(1, 3).value() = std::string{"active"};
        Ws.cell(1, 4).value() = std::string{"label"};
        Ws.cell(2, 1).value() = int64_t{7};
        Ws.cell(2, 2).value() = 1.25;
        Ws.cell(2, 3).value() = true;
        Ws.cell(2, 4).value() = std::string{"sword"};
        Ws.cell(3, 1).value() = int64_t{8};
        Ws.cell(3, 2).value() = 2.5;
        Ws.cell(3, 3).value() = false;
        Ws.setDimension("A1", "D3");   // 固定维度: D3 保持真空单元格(Empty→Nullable)
        Doc.save();
    }
    std::vector<std::byte> Bytes;
    {
        std::ifstream In{TempPath, std::ios::binary};
        REQUIRE(In.good());
        In.seekg(0, std::ios::end);
        size_t const Size = static_cast<size_t>(In.tellg());
        In.seekg(0, std::ios::beg);
        Bytes.resize(Size);
        In.read(reinterpret_cast<char*>(Bytes.data()), static_cast<std::streamsize>(Size));
        REQUIRE(In.good());
    }
    std::error_code Ec;
    std::filesystem::remove(TempPath, Ec);   // 用例结束前清理临时文件(与目录)
    std::filesystem::remove(TempDir, Ec);    // 目录为空时移除; 非空则忽略

    DatatableFixture Fixture;
    std::expected<Asset, ImportError> Result = Fixture.translate(Bytes, "gear.xlsx");
    REQUIRE(Result.has_value());
    TableWorkbook const* Workbook = Result->as<TableWorkbook>();
    REQUIRE(Workbook != nullptr);
    CHECK_EQ(Workbook->Name, std::string{"gear"});
    REQUIRE(Workbook->Sheets.size() == 1u);
    TableData const& Sheet = Workbook->Sheets[0];
    CHECK_EQ(Sheet.Name, std::string{"Sheet1"});
    CHECK_EQ(Sheet.RowCount, 2u);
    REQUIRE(Sheet.Columns.size() == 4u);
    CHECK_EQ(Sheet.Columns[0].Type, ETableColumnType::Int64);
    CHECK_EQ(Sheet.Columns[1].Type, ETableColumnType::Float64);
    CHECK_EQ(Sheet.Columns[2].Type, ETableColumnType::Bool);
    CHECK_EQ(Sheet.Columns[3].Type, ETableColumnType::String);
    CHECK(Sheet.Columns[3].Nullable);   // D3 为空
    std::vector<int64_t> const ExpectedIds{7, 8};
    std::vector<int64_t> const ExpectedFlags{1, 0};
    std::vector<std::string> const ExpectedLabels{"sword", ""};
    std::vector<uint8_t> const ExpectedLabelPresent{1, 0};
    CHECK(Sheet.ColumnData[0].Ints == ExpectedIds);
    CHECK_EQ(Sheet.ColumnData[1].Doubles[0], 1.25);
    CHECK_EQ(Sheet.ColumnData[1].Doubles[1], 2.5);
    CHECK(Sheet.ColumnData[2].Ints == ExpectedFlags);
    CHECK(Sheet.ColumnData[3].Strings == ExpectedLabels);
    CHECK(Sheet.ColumnData[3].Present == ExpectedLabelPresent);
}
#endif

// ============================ 资产 codec =====================================

TEST_CASE(DataTableAssetCodecRoundTrip)
{
    TableWorkbook Original;
    Original.Name = "codec";
    Original.Sheets.push_back(doMakeSampleTable());
    std::expected<std::vector<std::byte>, std::string> Bytes = serialize(Original);
    REQUIRE(Bytes.has_value());
    std::expected<Asset, std::string> Loaded = Asset::fromBytes(
        infra::Url::parse("codec.datatable"), EAssetType::DataTable, *Bytes);
    REQUIRE(Loaded.has_value());
    TableWorkbook const* Decoded = Loaded->as<TableWorkbook>();
    REQUIRE(Decoded != nullptr);
    CHECK_EQ(Decoded->Name, std::string{"codec"});
    REQUIRE(Decoded->Sheets.size() == 1u);
    doCheckDeepEqual(Original.Sheets[0], Decoded->Sheets[0]);
}
