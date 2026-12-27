// ============================================================================
// TableWorkbook.cpp — 工作簿负载的序列化实现(infra/asset/datatable)
// ============================================================================
//
// 序列化: 把每张表序列化为独立 SerdeADT 对象后按序嵌入 sheets 数组,
// 字段序固定 ⇒ 字节级确定性。反序列化: 解析外层对象后, 把每个 sheet
// 对象经引擎重新序列化为字节再交给 TableData::deserialize —— 单张表的
// 解析/校验逻辑只有一份, 且重序列化字节与原序列化完全一致(引擎确定性)。

#include <infra/asset/datatable/TableWorkbook.hpp>

#include <infra/serde/SerdeBinaryEngine.hpp>
#include <infra/serde/SerdeEngine.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>

#include <string>
#include <utility>

namespace infra::datatable {

std::expected<std::vector<std::byte>, std::string>
serialize(TableWorkbook const& Workbook)
{
    SerdeArray Sheets;
    Sheets.reserve(Workbook.Sheets.size());
    for (TableData const& Sheet : Workbook.Sheets) {
        std::expected<std::vector<std::byte>, std::string> Encoded = infra::datatable::serialize(Sheet);
        if (!Encoded) {
            return std::unexpected("datatable: serialize workbook: sheet '" + Sheet.Name
                                   + "': " + Encoded.error());
        }
        SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
        if (!Engine) {
            return std::unexpected("datatable: serialize workbook: binary serde backend unavailable");
        }
        std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(*Encoded);
        if (!Parsed) {
            return std::unexpected("datatable: serialize workbook: sheet '" + Sheet.Name
                                   + "': " + Parsed.error());
        }
        Sheets.push_back(std::move(*Parsed));
    }
    SerdeADT Root{SerdeObject{
        {"name", SerdeADT{Workbook.Name}},
        {"sheets", SerdeADT{std::move(Sheets)}},
    }};
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("datatable: serialize workbook: binary serde backend unavailable");
    }
    return Engine->serializeBytes(Root);
}

std::expected<TableWorkbook, std::string>
TableWorkbook::deserialize(std::span<std::byte const> Bytes)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("datatable: deserialize workbook: binary serde backend unavailable");
    }
    std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected("datatable: deserialize workbook: " + Parsed.error());
    }
    SerdeADT const& Root = *Parsed;
    if (!Root.isObject()) {
        return std::unexpected("datatable: deserialize workbook: root must be an object");
    }
    TableWorkbook Workbook;
    SerdeADT const* Field = Root.find("name");
    if (!Field || !Field->isString()) {
        return std::unexpected("datatable: deserialize workbook: missing/invalid field 'name'");
    }
    Workbook.Name = Field->asString();
    Field = Root.find("sheets");
    if (!Field || !Field->isArray()) {
        return std::unexpected("datatable: deserialize workbook: missing/invalid field 'sheets'");
    }
    SerdeArray const& SheetsArr = Field->asArray();
    Workbook.Sheets.reserve(SheetsArr.size());
    for (size_t SheetIndex = 0; SheetIndex < SheetsArr.size(); ++SheetIndex) {
        SerdeADT const& Sheet = SheetsArr[SheetIndex];
        if (!Sheet.isObject()) {
            return std::unexpected("datatable: deserialize workbook: sheets["
                                   + std::to_string(SheetIndex) + "] must be an object");
        }
        std::expected<std::vector<std::byte>, std::string> Encoded = Engine->serializeBytes(Sheet);
        if (!Encoded) {
            return std::unexpected("datatable: deserialize workbook: sheets["
                                   + std::to_string(SheetIndex) + "]: " + Encoded.error());
        }
        std::expected<TableData, std::string> Decoded = TableData::deserialize(*Encoded);
        if (!Decoded) {
            return std::unexpected("datatable: deserialize workbook: sheets["
                                   + std::to_string(SheetIndex) + "]: " + Decoded.error());
        }
        Workbook.Sheets.push_back(std::move(*Decoded));
    }
    return Workbook;
}

} // namespace infra::datatable
