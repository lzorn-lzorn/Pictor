// ============================================================================
// TableData.cpp — 数据表列式中间表示的序列化与主键索引(infra/asset/datatable)
// ============================================================================
//
// 序列化经 infra::serde 二进制后端(SerdeBinaryEngine)手写 ADT 构造:
// 字段序固定 ⇒ 字节级确定性; 数值向量以 SerdeBinary 原始字节块小端
// 直写(格式面向小端平台)。反序列化对每个字段判型 + 界内校验 + 不变量
// 复核, 任意损坏输入不崩溃。
//
// 主键索引为开放寻址哈希表(线性探测, 容量 2 的幂 ≥ 2×RowCount):
// 空槽哨兵 = 0, 键哈希恰为 0 时重映射到固定哨兵; 插入时比较实际键值,
// 哈希碰撞不误判; 重复键显式拒绝。查询为防御式实现(容量非 2 的幂、
// 表满等退化输入恒终止)。

#include <infra/asset/datatable/TableData.hpp>

#include <infra/math/Hash.hpp>
#include <infra/serde/SerdeBinaryEngine.hpp>
#include <infra/serde/SerdeEngine.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>

#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace infra::datatable {

namespace {

constexpr uint64_t GsHashZeroRemap = 0x9E3779B97F4A7C15ULL;  // 哈希恰为 0 时重映射

// ============================ 向量 ↔ 二进制块 ===============================

/** @brief 向量 → 原始字节块(小端直写; 格式面向小端平台)。 */
template <typename T>
SerdeBinary doBinaryBlock(std::vector<T> const& Values)
{
    auto const* First = reinterpret_cast<std::byte const*>(Values.data());
    return SerdeBinary{First, First + Values.size() * sizeof(T)};
}

/** @brief 原始字节块 → 向量(大小必须整除元素宽)。 */
template <typename T>
std::expected<void, std::string> doFillBlock(SerdeBinary const& Block,
                                             std::vector<T>& Out,
                                             std::string_view What)
{
    if (Block.size() % sizeof(T) != 0) {
        return std::unexpected("datatable: binary block '" + std::string(What)
                               + "' size " + std::to_string(Block.size())
                               + " is not a multiple of " + std::to_string(sizeof(T)));
    }
    Out.resize(Block.size() / sizeof(T));
    if (!Block.empty()) {
        std::memcpy(Out.data(), Block.data(), Block.size());
    }
    return {};
}

// ============================ 键哈希与比较 ===================================

/** @brief Int 键哈希: 8 字节小端字节序列的 FNV-1a64(0 重映射)。 */
uint64_t doHashInt64(int64_t Key) noexcept
{
    uint64_t Hash = infra::hash::FnvOffsetBasis64;
    for (uint32_t Shift = 0; Shift < 64; Shift += 8) {
        Hash ^= static_cast<uint8_t>(static_cast<uint64_t>(Key) >> Shift);
        Hash *= infra::hash::FnvPrime64;
    }
    return Hash == 0 ? GsHashZeroRemap : Hash;
}

/** @brief String 键哈希: UTF-8 字节序列的 FNV-1a64(0 重映射)。 */
uint64_t doHashString(std::string_view Key) noexcept
{
    uint64_t Hash = infra::hash::fnv1a64(
        reinterpret_cast<uint8_t const*>(Key.data()), Key.size());
    return Hash == 0 ? GsHashZeroRemap : Hash;
}

/** @brief 比较两行的主键实际值(哈希碰撞裁决; 不区分行号先后)。 */
bool doKeyEquals(TableData const& Table, size_t RowA, size_t RowB) noexcept
{
    TableColumnData const& Column = Table.ColumnData[Table.PrimaryColumn];
    switch (Table.Columns[Table.PrimaryColumn].Type) {
    case ETableColumnType::String:
        return Column.Strings[RowA] == Column.Strings[RowB];
    default:   // Int32/Int64/Bool
        return Column.Ints[RowA] == Column.Ints[RowB];
    }
}

// ============================ 不变量校验 =====================================

/**
 * @brief 复核 TableData 不变量(serialize/buildIndex/deserialize 共用)。
 * @return 失败诊断(含表名/列名/列号定位)
 */
std::expected<void, std::string> doValidate(TableData const& Table)
{
    if (Table.Columns.size() != Table.ColumnData.size()) {
        return std::unexpected("datatable: table '" + Table.Name + "': "
                               + std::to_string(Table.Columns.size())
                               + " column metas but " + std::to_string(Table.ColumnData.size())
                               + " column data vectors");
    }
    if (Table.Columns.empty()) {
        if (Table.RowCount != 0) {
            return std::unexpected("datatable: table '" + Table.Name
                                   + "': no columns but RowCount > 0");
        }
        return {};
    }
    if (Table.PrimaryColumn >= Table.Columns.size()) {
        return std::unexpected("datatable: table '" + Table.Name + "': primary column "
                               + std::to_string(Table.PrimaryColumn) + " out of range [0, "
                               + std::to_string(Table.Columns.size()) + ")");
    }
    for (size_t ColumnIndex = 0; ColumnIndex < Table.Columns.size(); ++ColumnIndex) {
        TableColumnMeta const& Meta = Table.Columns[ColumnIndex];
        TableColumnData const& Data = Table.ColumnData[ColumnIndex];
        std::string const Where = "datatable: table '" + Table.Name + "', column "
                                  + std::to_string(ColumnIndex) + " ('" + Meta.Name + "'): ";
        if (Data.Present.size() != Table.RowCount) {
            return std::unexpected(Where + "Present size " + std::to_string(Data.Present.size())
                                   + " != RowCount " + std::to_string(Table.RowCount));
        }
        switch (Meta.Type) {
        case ETableColumnType::Int32:
        case ETableColumnType::Int64:
        case ETableColumnType::Bool:
            if (Data.Ints.size() != Table.RowCount || !Data.Doubles.empty()
                || !Data.Strings.empty()) {
                return std::unexpected(Where + "Int32/Int64/Bool column must use Ints only (size == RowCount)");
            }
            break;
        case ETableColumnType::Float64:
            if (Data.Doubles.size() != Table.RowCount || !Data.Ints.empty()
                || !Data.Strings.empty()) {
                return std::unexpected(Where + "Float64 column must use Doubles only (size == RowCount)");
            }
            break;
        case ETableColumnType::String:
            if (Data.Strings.size() != Table.RowCount || !Data.Ints.empty()
                || !Data.Doubles.empty()) {
                return std::unexpected(Where + "String column must use Strings only (size == RowCount)");
            }
            break;
        default:
            return std::unexpected(Where + "unknown column type "
                                   + std::to_string(static_cast<uint8_t>(Meta.Type)));
        }
    }
    return {};
}

} // namespace

// ============================ TableData 序列化 ==============================

std::expected<std::vector<std::byte>, std::string> serialize(TableData const& Table)
{
    if (auto Valid = doValidate(Table); !Valid) {
        return std::unexpected("datatable: serialize: " + Valid.error());
    }
    SerdeArray Columns;
    Columns.reserve(Table.Columns.size());
    for (TableColumnMeta const& Meta : Table.Columns) {
        Columns.push_back(SerdeADT{SerdeObject{
            {"name", SerdeADT{Meta.Name}},
            {"type", SerdeADT{static_cast<int64_t>(Meta.Type)}},
            {"nullable", SerdeADT{Meta.Nullable}},
        }});
    }
    SerdeArray ColumnDataArr;
    ColumnDataArr.reserve(Table.ColumnData.size());
    for (TableColumnData const& Data : Table.ColumnData) {
        SerdeArray Strings;
        Strings.reserve(Data.Strings.size());
        for (std::string const& Value : Data.Strings) {
            Strings.push_back(SerdeADT{Value});
        }
        ColumnDataArr.push_back(SerdeADT{SerdeObject{
            {"ints", SerdeADT{doBinaryBlock(Data.Ints)}},
            {"doubles", SerdeADT{doBinaryBlock(Data.Doubles)}},
            {"strings", SerdeADT{std::move(Strings)}},
            {"present", SerdeADT{doBinaryBlock(Data.Present)}},
        }});
    }
    SerdeADT Root{SerdeObject{
        {"name", SerdeADT{Table.Name}},
        {"primaryColumn", SerdeADT{static_cast<int64_t>(Table.PrimaryColumn)}},
        {"columns", SerdeADT{std::move(Columns)}},
        {"columnData", SerdeADT{std::move(ColumnDataArr)}},
        {"rowCount", SerdeADT{static_cast<int64_t>(Table.RowCount)}},
    }};
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("datatable: serialize: binary serde backend unavailable");
    }
    return Engine->serializeBytes(Root);
}

std::expected<TableData, std::string> TableData::deserialize(std::span<std::byte const> Bytes)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("datatable: deserialize: binary serde backend unavailable");
    }
    std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected("datatable: deserialize: " + Parsed.error());
    }
    SerdeADT const& Root = *Parsed;
    if (!Root.isObject()) {
        return std::unexpected("datatable: deserialize: root must be an object");
    }
    TableData Table;

    SerdeADT const* Field = Root.find("name");
    if (!Field || !Field->isString()) {
        return std::unexpected("datatable: deserialize: missing/invalid field 'name'");
    }
    Table.Name = Field->asString();

    Field = Root.find("primaryColumn");
    if (!Field || !Field->isInt()) {
        return std::unexpected("datatable: deserialize: missing/invalid field 'primaryColumn'");
    }
    int64_t const Primary = Field->asInt();
    if (Primary < 0 || static_cast<uint64_t>(Primary) > std::numeric_limits<uint32_t>::max()) {
        return std::unexpected("datatable: deserialize: 'primaryColumn' out of range: "
                               + std::to_string(Primary));
    }
    Table.PrimaryColumn = static_cast<uint32_t>(Primary);

    Field = Root.find("rowCount");
    if (!Field || !Field->isInt()) {
        return std::unexpected("datatable: deserialize: missing/invalid field 'rowCount'");
    }
    int64_t const Rows = Field->asInt();
    if (Rows < 0) {
        return std::unexpected("datatable: deserialize: 'rowCount' out of range: "
                               + std::to_string(Rows));
    }
    Table.RowCount = static_cast<size_t>(Rows);

    Field = Root.find("columns");
    if (!Field || !Field->isArray()) {
        return std::unexpected("datatable: deserialize: missing/invalid field 'columns'");
    }
    SerdeArray const& ColumnsArr = Field->asArray();
    Table.Columns.reserve(ColumnsArr.size());
    for (size_t ColumnIndex = 0; ColumnIndex < ColumnsArr.size(); ++ColumnIndex) {
        SerdeADT const& Meta = ColumnsArr[ColumnIndex];
        std::string const Where = "datatable: deserialize: columns["
                                  + std::to_string(ColumnIndex) + "] ";
        if (!Meta.isObject()) {
            return std::unexpected(Where + "must be an object");
        }
        TableColumnMeta Column;
        Field = Meta.find("name");
        if (!Field || !Field->isString()) {
            return std::unexpected(Where + "missing/invalid field 'name'");
        }
        Column.Name = Field->asString();
        Field = Meta.find("type");
        if (!Field || !Field->isInt()) {
            return std::unexpected(Where + "missing/invalid field 'type'");
        }
        int64_t const TypeValue = Field->asInt();
        if (TypeValue < 0 || TypeValue > 4) {
            return std::unexpected(Where + "'type' out of range: "
                                   + std::to_string(TypeValue));
        }
        Column.Type = static_cast<ETableColumnType>(TypeValue);
        Field = Meta.find("nullable");
        if (!Field || !Field->isBool()) {
            return std::unexpected(Where + "missing/invalid field 'nullable'");
        }
        Column.Nullable = Field->asBool();
        Table.Columns.push_back(std::move(Column));
    }

    Field = Root.find("columnData");
    if (!Field || !Field->isArray()) {
        return std::unexpected("datatable: deserialize: missing/invalid field 'columnData'");
    }
    SerdeArray const& ColumnDataArr = Field->asArray();
    if (ColumnDataArr.size() != Table.Columns.size()) {
        return std::unexpected("datatable: deserialize: columnData count "
                               + std::to_string(ColumnDataArr.size())
                               + " != columns count " + std::to_string(Table.Columns.size()));
    }
    Table.ColumnData.reserve(ColumnDataArr.size());
    for (size_t ColumnIndex = 0; ColumnIndex < ColumnDataArr.size(); ++ColumnIndex) {
        SerdeADT const& Entry = ColumnDataArr[ColumnIndex];
        std::string const Where = "datatable: deserialize: columnData["
                                  + std::to_string(ColumnIndex) + "] ";
        if (!Entry.isObject()) {
            return std::unexpected(Where + "must be an object");
        }
        TableColumnData Data;
        Field = Entry.find("ints");
        if (!Field || !Field->isBinary()) {
            return std::unexpected(Where + "missing/invalid field 'ints'");
        }
        if (auto Filled = doFillBlock(Field->asBinary(), Data.Ints, "ints"); !Filled) {
            return std::unexpected(std::move(Filled.error()));
        }
        Field = Entry.find("doubles");
        if (!Field || !Field->isBinary()) {
            return std::unexpected(Where + "missing/invalid field 'doubles'");
        }
        if (auto Filled = doFillBlock(Field->asBinary(), Data.Doubles, "doubles"); !Filled) {
            return std::unexpected(std::move(Filled.error()));
        }
        Field = Entry.find("strings");
        if (!Field || !Field->isArray()) {
            return std::unexpected(Where + "missing/invalid field 'strings'");
        }
        for (size_t ValueIndex = 0; ValueIndex < Field->asArray().size(); ++ValueIndex) {
            SerdeADT const& Element = Field->asArray()[ValueIndex];
            if (!Element.isString()) {
                return std::unexpected(Where + "strings[" + std::to_string(ValueIndex)
                                       + "] must be a string");
            }
            Data.Strings.push_back(Element.asString());
        }
        Field = Entry.find("present");
        if (!Field || !Field->isBinary()) {
            return std::unexpected(Where + "missing/invalid field 'present'");
        }
        if (auto Filled = doFillBlock(Field->asBinary(), Data.Present, "present"); !Filled) {
            return std::unexpected(std::move(Filled.error()));
        }
        Table.ColumnData.push_back(std::move(Data));
    }

    if (auto Valid = doValidate(Table); !Valid) {
        return std::unexpected("datatable: deserialize: " + Valid.error());
    }
    return Table;
}

// ============================ 主键哈希索引 ===================================

std::expected<void, std::string> buildIndex(TableData const& Table, TableHashIndex& Index)
{
    if (auto Valid = doValidate(Table); !Valid) {
        return std::unexpected("datatable: buildIndex: " + Valid.error());
    }
    Index.Slots.clear();
    Index.SlotRows.clear();
    if (Table.RowCount == 0) {
        return {};
    }
    ETableColumnType const KeyType = Table.Columns[Table.PrimaryColumn].Type;
    if (KeyType != ETableColumnType::Int32 && KeyType != ETableColumnType::Int64
        && KeyType != ETableColumnType::String) {
        return std::unexpected("datatable: buildIndex: primary column '"
                               + Table.Columns[Table.PrimaryColumn].Name + "' of table '"
                               + Table.Name + "' has type "
                               + std::string(tableColumnTypeName(KeyType))
                               + "; only int32/int64/string can be primary keys");
    }
    size_t Capacity = 16;
    while (Capacity < Table.RowCount * 2) {
        Capacity *= 2;
    }
    size_t const Mask = Capacity - 1;
    Index.Slots.assign(Capacity, 0);
    Index.SlotRows.assign(Capacity, 0);
    TableColumnData const& KeyColumn = Table.ColumnData[Table.PrimaryColumn];
    for (size_t Row = 0; Row < Table.RowCount; ++Row) {
        if (KeyColumn.Present[Row] == 0) {
            return std::unexpected("datatable: buildIndex: empty primary key at row "
                                   + std::to_string(Row) + " in table '" + Table.Name + "'");
        }
        uint64_t Hash = KeyType == ETableColumnType::String
                            ? doHashString(KeyColumn.Strings[Row])
                            : doHashInt64(KeyColumn.Ints[Row]);
        if (KeyType == ETableColumnType::String && KeyColumn.Strings[Row].empty()) {
            return std::unexpected("datatable: buildIndex: empty primary key at row "
                                   + std::to_string(Row) + " in table '" + Table.Name + "'");
        }
        size_t Slot = static_cast<size_t>(Hash) & Mask;
        for (;;) {
            if (Index.Slots[Slot] == 0) {
                Index.Slots[Slot] = Hash;
                Index.SlotRows[Slot] = static_cast<uint32_t>(Row);
                break;
            }
            if (Index.Slots[Slot] == Hash && doKeyEquals(Table, Row, Index.SlotRows[Slot])) {
                return std::unexpected("datatable: buildIndex: duplicate primary key at rows "
                                       + std::to_string(Index.SlotRows[Slot]) + " and "
                                       + std::to_string(Row) + " in table '" + Table.Name + "'");
            }
            Slot = (Slot + 1) & Mask;
        }
    }
    return {};
}

std::optional<uint32_t> findRow(TableData const& Table, TableHashIndex const& Index,
                                int64_t Key) noexcept
{
    if (Table.RowCount == 0 || Index.Slots.empty()
        || Index.Slots.size() != Index.SlotRows.size() || Table.Columns.empty()
        || Table.PrimaryColumn >= Table.Columns.size()) {
        return std::nullopt;
    }
    ETableColumnType const KeyType = Table.Columns[Table.PrimaryColumn].Type;
    if (KeyType != ETableColumnType::Int32 && KeyType != ETableColumnType::Int64) {
        return std::nullopt;
    }
    size_t const Capacity = Index.Slots.size();
    if ((Capacity & (Capacity - 1)) != 0) {
        return std::nullopt;   // 容量必须是 2 的幂(防御损坏索引)
    }
    uint64_t const Hash = doHashInt64(Key);
    size_t const Mask = Capacity - 1;
    size_t Slot = static_cast<size_t>(Hash) & Mask;
    for (size_t Step = 0; Step < Capacity; ++Step) {
        uint64_t const Stored = Index.Slots[Slot];
        if (Stored == 0) {
            return std::nullopt;
        }
        if (Stored == Hash) {
            uint32_t const Row = Index.SlotRows[Slot];
            TableColumnData const& KeyColumn = Table.ColumnData[Table.PrimaryColumn];
            if (Row < Table.RowCount && KeyColumn.Present[Row] != 0
                && KeyColumn.Ints[Row] == Key) {
                return Row;
            }
        }
        Slot = (Slot + 1) & Mask;
    }
    return std::nullopt;
}

std::optional<uint32_t> findRow(TableData const& Table, TableHashIndex const& Index,
                                std::string_view Key) noexcept
{
    if (Table.RowCount == 0 || Index.Slots.empty()
        || Index.Slots.size() != Index.SlotRows.size() || Table.Columns.empty()
        || Table.PrimaryColumn >= Table.Columns.size()) {
        return std::nullopt;
    }
    if (Table.Columns[Table.PrimaryColumn].Type != ETableColumnType::String) {
        return std::nullopt;
    }
    size_t const Capacity = Index.Slots.size();
    if ((Capacity & (Capacity - 1)) != 0) {
        return std::nullopt;
    }
    uint64_t const Hash = doHashString(Key);
    size_t const Mask = Capacity - 1;
    size_t Slot = static_cast<size_t>(Hash) & Mask;
    for (size_t Step = 0; Step < Capacity; ++Step) {
        uint64_t const Stored = Index.Slots[Slot];
        if (Stored == 0) {
            return std::nullopt;
        }
        if (Stored == Hash) {
            uint32_t const Row = Index.SlotRows[Slot];
            TableColumnData const& KeyColumn = Table.ColumnData[Table.PrimaryColumn];
            if (Row < Table.RowCount && KeyColumn.Present[Row] != 0
                && KeyColumn.Strings[Row] == Key) {
                return Row;
            }
        }
        Slot = (Slot + 1) & Mask;
    }
    return std::nullopt;
}

// ============================ 索引序列化 =====================================

std::expected<std::vector<std::byte>, std::string> serializeIndex(TableHashIndex const& Index)
{
    if (Index.Slots.size() != Index.SlotRows.size()) {
        return std::unexpected("datatable: serializeIndex: slots/slotRows count mismatch");
    }
    if (!Index.Slots.empty() && (Index.Slots.size() & (Index.Slots.size() - 1)) != 0) {
        return std::unexpected("datatable: serializeIndex: capacity must be a power of two");
    }
    SerdeADT Root{SerdeObject{
        {"slots", SerdeADT{doBinaryBlock(Index.Slots)}},
        {"slotRows", SerdeADT{doBinaryBlock(Index.SlotRows)}},
    }};
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("datatable: serializeIndex: binary serde backend unavailable");
    }
    return Engine->serializeBytes(Root);
}

std::expected<TableHashIndex, std::string> deserializeIndex(std::span<std::byte const> Bytes)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (!Engine) {
        return std::unexpected("datatable: deserializeIndex: binary serde backend unavailable");
    }
    std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected("datatable: deserializeIndex: " + Parsed.error());
    }
    SerdeADT const& Root = *Parsed;
    if (!Root.isObject()) {
        return std::unexpected("datatable: deserializeIndex: root must be an object");
    }
    TableHashIndex Index;
    SerdeADT const* Field = Root.find("slots");
    if (!Field || !Field->isBinary()) {
        return std::unexpected("datatable: deserializeIndex: missing/invalid field 'slots'");
    }
    if (auto Filled = doFillBlock(Field->asBinary(), Index.Slots, "slots"); !Filled) {
        return std::unexpected(std::move(Filled.error()));
    }
    Field = Root.find("slotRows");
    if (!Field || !Field->isBinary()) {
        return std::unexpected("datatable: deserializeIndex: missing/invalid field 'slotRows'");
    }
    if (auto Filled = doFillBlock(Field->asBinary(), Index.SlotRows, "slotRows"); !Filled) {
        return std::unexpected(std::move(Filled.error()));
    }
    if (Index.Slots.size() != Index.SlotRows.size()) {
        return std::unexpected("datatable: deserializeIndex: slots/slotRows count mismatch");
    }
    if (!Index.Slots.empty() && (Index.Slots.size() & (Index.Slots.size() - 1)) != 0) {
        return std::unexpected("datatable: deserializeIndex: capacity must be a power of two");
    }
    return Index;
}

} // namespace infra::datatable
