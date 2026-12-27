#pragma once
// ============================================================================
// SerdeBinaryEngine.hpp — 二进制序列化后端(SerdeADT ↔ 字节)
// ============================================================================
//
// [定位]
//   与 JSON/TOML/INI 并列的第四个后端, 服务资产负载与紧凑交换: 确定性
//   (声明序 = 字节序, 无时间戳)、小端、自描述、全量界内校验。本引擎
//   不感知任何业务类型 —— 反射层(SerdeReflect)与信封层(.asset)才是
//   语义的拥有者, 本引擎只承诺 "SerdeADT ↔ 字节" 的往返保真。
//
// [编码规则]
//   值 = 1 字节标签 + 载荷:
//     0x00 null        无载荷
//     0x01 false       无载荷
//     0x02 true        无载荷
//     0x03 int         有符号 zigzag 变长
//     0x04 uint        无符号变长
//     0x05 f64         8B 小端 IEEE754(ADT 数值模型只有 double)
//     0x06 string      varint 字节长 + UTF-8 字节
//     0x07 binary      varint 字节长 + 原始字节(反射 binary_block 的载体)
//     0x08 datetime    8B 小端 int64(自 epoch 纳秒)
//     0x09 array       varint 元素数 + 元素…
//     0x0A object      varint 字段数 + metaFlags(1B) + [TypeHash u64]
//                      + [SchemaVersion varint] + (string 字段名 + 值)…
//     0x0B tagged      string 标签 + 值(SerdeMetadata::Tag)
//   metaFlags: bit0 = 携带 TypeHash; bit1 = 携带 SchemaVersion
//   (反射注册类型由 SerdeReflect 写入, 供消费方校验类型与版本)。
//   变长整数 = 小端 7bit 组, 最高位续; zigzag = (n<<1)^(n>>63)。
//   SerdeMetadata 的 Comments/StringEncoding/Endianness/Timezone 不编码
//   (诊断/提示性质, 非值语义)。
//
// [反序列化防御]
//   所有读取逐字节界内校验, 截断/越界返回带偏移的诊断; 嵌套深度上限
//   (256, 防栈耗尽); 结尾多余字节显式拒绝。任意输入不崩溃、不未定义。
//
// [线程契约] 纯函数, 无静态可变状态; 任意线程可并发调用。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <infra/common/Exception.hpp>
#include <infra/serde/SerdeEngine.hpp>

namespace infra::serde {

// ========================= 编码原语 =========================

/** @brief 追加型字节写出器(小端; 变长/zigzag 见头注释)。 */
class BinaryWriter {
public:
    void doWriteByte(uint8_t Byte) { Bytes.push_back(static_cast<std::byte>(Byte)); }

    void doWriteBytes(std::span<std::byte const> In) {
        Bytes.insert(Bytes.end(), In.begin(), In.end());
    }

    /** @brief 无符号 64 位变长整数(小端 7bit 组, 最高位续)。 */
    void doWriteVarint(uint64_t Value) {
        while (Value >= 0x80u) {
            doWriteByte(static_cast<uint8_t>(Value) | 0x80u);
            Value >>= 7;
        }
        doWriteByte(static_cast<uint8_t>(Value));
    }

    /** @brief 有符号整数 zigzag 映射后变长编码。 */
    void doWriteSigned(int64_t Value) {
        uint64_t const Zigzag = (static_cast<uint64_t>(Value) << 1)
                                ^ static_cast<uint64_t>(Value >> 63);
        doWriteVarint(Zigzag);
    }

    /** @brief 8 字节小端无符号整数。 */
    void doWriteU64LittleEndian(uint64_t Value) {
        for (uint32_t Shift = 0; Shift < 64; Shift += 8) {
            doWriteByte(static_cast<uint8_t>(Value >> Shift));
        }
    }

    [[nodiscard]] std::vector<std::byte> doTakeBytes() && { return std::move(Bytes); }

private:
    std::vector<std::byte> Bytes;
};

// ========================= 解码原语(全量界内校验) =========================

/** @brief 只读字节读取器; 所有读取越界即置 Err, 后续读取短路返回。 */
class BinaryReader {
public:
    explicit BinaryReader(std::span<std::byte const> In) : Data(In) {}

    [[nodiscard]] bool hasError() const noexcept { return !Err.empty(); }
    [[nodiscard]] std::string const &error() const noexcept { return Err; }
    [[nodiscard]] size_t position() const noexcept { return Pos; }
    [[nodiscard]] size_t remaining() const noexcept { return Data.size() - Pos; }

    uint8_t readByte()
    {
        if (hasError()) {
            return 0;
        }
        if (Pos >= Data.size()) {
            failAt("byte");
            return 0;
        }
        return static_cast<uint8_t>(Data[Pos++]);
    }

    uint64_t readVarint()
    {
        if (hasError()) {
            return 0;
        }
        uint64_t Value = 0;
        uint32_t Shift = 0;
        while (true) {
            if (Pos >= Data.size()) {
                failAt("varint");
                return 0;
            }
            uint8_t const Byte = static_cast<uint8_t>(Data[Pos++]);
            if (Shift >= 64 || (Shift == 63 && (Byte & 0xFEu) != 0)) {
                failAt("varint overflow");
                return 0;
            }
            Value |= static_cast<uint64_t>(Byte & 0x7Fu) << Shift;
            if ((Byte & 0x80u) == 0) {
                return Value;
            }
            Shift += 7;
        }
    }

    int64_t readSigned()
    {
        uint64_t const Zigzag = readVarint();
        return static_cast<int64_t>(Zigzag >> 1) ^ -static_cast<int64_t>(Zigzag & 1u);
    }

    uint64_t readU64LittleEndian()
    {
        if (hasError()) {
            return 0;
        }
        if (remaining() < 8) {
            failAt("u64");
            return 0;
        }
        uint64_t Value = 0;
        for (uint32_t Shift = 0; Shift < 64; Shift += 8) {
            Value |= static_cast<uint64_t>(static_cast<uint8_t>(Data[Pos++])) << Shift;
        }
        return Value;
    }

    /** @brief 读取长度前缀字节段(返回视图; 越界置 Err)。 */
    std::span<std::byte const> readBlob()
    {
        if (hasError()) {
            return {};
        }
        uint64_t const Length = readVarint();
        if (hasError()) {
            return {};
        }
        if (Length > remaining()) {
            failAt("blob");
            return {};
        }
        std::span<std::byte const> const Blob = Data.subspan(Pos, static_cast<size_t>(Length));
        Pos += static_cast<size_t>(Length);
        return Blob;
    }

    void finish()
    {
        if (!hasError() && Pos != Data.size()) {
            Err = "binary: trailing bytes at offset " + std::to_string(Pos);
        }
    }

private:
    void failAt(std::string_view What)
    {
        Err = "binary: truncated input reading " + std::string(What) + " at offset "
              + std::to_string(Pos);
    }

    std::span<std::byte const> Data;
    size_t Pos{0};
    std::string Err;
};

// ========================= 标签与工具常量 =========================

namespace detail {
inline constexpr uint8_t TagNull = 0x00;
inline constexpr uint8_t TagFalse = 0x01;
inline constexpr uint8_t TagTrue = 0x02;
inline constexpr uint8_t TagInt = 0x03;
inline constexpr uint8_t TagUint = 0x04;
inline constexpr uint8_t TagDouble = 0x05;
inline constexpr uint8_t TagString = 0x06;
inline constexpr uint8_t TagBinary = 0x07;
inline constexpr uint8_t TagDatetime = 0x08;
inline constexpr uint8_t TagArray = 0x09;
inline constexpr uint8_t TagObject = 0x0A;
inline constexpr uint8_t TagTagged = 0x0B;

inline constexpr uint8_t MetaFlagTypeHash = 0x01;
inline constexpr uint8_t MetaFlagSchemaVersion = 0x02;
inline constexpr uint32_t MaxNestingDepth = 256;

/** @brief 字符串视图 → 字节 span 的免拷贝中转。 */
inline std::span<std::byte const> spanOfString(std::string_view Text)
{
    return std::span<std::byte const>{
        reinterpret_cast<std::byte const *>(Text.data()), Text.size()};
}

inline std::string_view stringOfBlob(std::span<std::byte const> Blob)
{
    return std::string_view{reinterpret_cast<char const *>(Blob.data()), Blob.size()};
}

/** @brief 双精度位模式 ↔ 小端 8 字节(逐字节搬运, 不依赖内存表示)。 */
inline uint64_t doubleToBits(double Value)
{
    static_assert(sizeof(double) == 8, "double must be 8 bytes");
    uint64_t Bits = 0;
    auto const *Source = reinterpret_cast<unsigned char const *>(&Value);
    for (uint32_t Index = 0; Index < 8; ++Index) {
        Bits |= static_cast<uint64_t>(Source[Index]) << (Index * 8);
    }
    return Bits;
}

inline double bitsToDouble(uint64_t Bits)
{
    double Value = 0.0;
    auto *Dest = reinterpret_cast<unsigned char *>(&Value);
    for (uint32_t Index = 0; Index < 8; ++Index) {
        Dest[Index] = static_cast<unsigned char>(Bits >> (Index * 8));
    }
    return Value;
}
} // namespace detail

// ========================= 编码: SerdeADT → 字节 =========================

namespace detail {
inline void writeValue(BinaryWriter &Writer, SerdeADT const &Adt, uint32_t Depth)
{
    if (Depth > MaxNestingDepth) {
        throwInvalidArgumentException(std::source_location::current(),
                                      "serde binary: nesting depth exceeds {}",
                                      MaxNestingDepth);
    }
    // 携带 Tag 元数据: 包裹为 tagged 节点, 内层不再重复携带标签
    if (Adt.metadata().Tag) {
        Writer.doWriteByte(TagTagged);
        std::string const &Tag = *Adt.metadata().Tag;
        Writer.doWriteVarint(Tag.size());
        Writer.doWriteBytes(spanOfString(Tag));
        SerdeADT Inner = Adt;
        Inner.metadata() = SerdeMetadata{};
        writeValue(Writer, Inner, Depth + 1);
        return;
    }
    Adt.match([&](auto const &Item) {
        using T = std::decay_t<decltype(Item)>;
        if constexpr (std::is_same_v<T, std::monostate>) {
            Writer.doWriteByte(TagNull);
        } else if constexpr (std::is_same_v<T, bool>) {
            Writer.doWriteByte(Item ? TagTrue : TagFalse);
        } else if constexpr (std::is_same_v<T, std::int64_t>) {
            Writer.doWriteByte(TagInt);
            Writer.doWriteSigned(Item);
        } else if constexpr (std::is_same_v<T, std::uint64_t>) {
            Writer.doWriteByte(TagUint);
            Writer.doWriteVarint(Item);
        } else if constexpr (std::is_same_v<T, double>) {
            Writer.doWriteByte(TagDouble);
            Writer.doWriteU64LittleEndian(doubleToBits(Item));
        } else if constexpr (std::is_same_v<T, std::string>) {
            Writer.doWriteByte(TagString);
            Writer.doWriteVarint(Item.size());
            Writer.doWriteBytes(spanOfString(Item));
        } else if constexpr (std::is_same_v<T, SerdeBinary>) {
            Writer.doWriteByte(TagBinary);
            Writer.doWriteVarint(Item.size());
            Writer.doWriteBytes(Item);
        } else if constexpr (std::is_same_v<T, std::chrono::system_clock::time_point>) {
            Writer.doWriteByte(TagDatetime);
            auto const Nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   Item.time_since_epoch())
                                   .count();
            Writer.doWriteU64LittleEndian(static_cast<uint64_t>(Nanos));
        } else if constexpr (std::is_same_v<T, SerdeArray>) {
            Writer.doWriteByte(TagArray);
            Writer.doWriteVarint(Item.size());
            for (SerdeADT const &Element : Item) {
                writeValue(Writer, Element, Depth + 1);
            }
        } else if constexpr (std::is_same_v<T, SerdeObject>) {
            Writer.doWriteByte(TagObject);
            Writer.doWriteVarint(Item.size());
            uint8_t MetaFlags = 0;
            SerdeMetadata const &Meta = Adt.metadata();
            if (Meta.TypeHash) {
                MetaFlags |= MetaFlagTypeHash;
            }
            if (Meta.SchemaVersion) {
                MetaFlags |= MetaFlagSchemaVersion;
            }
            Writer.doWriteByte(MetaFlags);
            if (Meta.TypeHash) {
                Writer.doWriteU64LittleEndian(*Meta.TypeHash);
            }
            if (Meta.SchemaVersion) {
                Writer.doWriteVarint(*Meta.SchemaVersion);
            }
            for (auto const &[Key, Value] : Item) {
                Writer.doWriteByte(TagString);
                Writer.doWriteVarint(Key.size());
                Writer.doWriteBytes(spanOfString(Key));
                writeValue(Writer, Value, Depth + 1);
            }
        }
    });
}
} // namespace detail

// ========================= 解码: 字节 → SerdeADT =========================

namespace detail {
inline std::expected<SerdeADT, std::string> readValue(BinaryReader &Reader, uint32_t Depth)
{
    if (Depth > MaxNestingDepth) {
        return std::unexpected("binary: nesting depth exceeds "
                               + std::to_string(MaxNestingDepth));
    }
    uint8_t const Tag = Reader.readByte();
    if (Reader.hasError()) {
        return std::unexpected(Reader.error());
    }
    switch (Tag) {
    case TagNull: {
        return SerdeADT{nullptr};
    }
    case TagFalse: {
        return SerdeADT{false};
    }
    case TagTrue: {
        return SerdeADT{true};
    }
    case TagInt: {
        int64_t const Value = Reader.readSigned();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        return SerdeADT{Value};
    }
    case TagUint: {
        uint64_t const Value = Reader.readVarint();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        return SerdeADT{Value};
    }
    case TagDouble: {
        uint64_t const Bits = Reader.readU64LittleEndian();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        return SerdeADT{bitsToDouble(Bits)};
    }
    case TagString: {
        std::span<std::byte const> const Blob = Reader.readBlob();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        return SerdeADT{std::string{stringOfBlob(Blob)}};
    }
    case TagBinary: {
        std::span<std::byte const> const Blob = Reader.readBlob();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        return SerdeADT{SerdeBinary{Blob.begin(), Blob.end()}};
    }
    case TagDatetime: {
        uint64_t const Raw = Reader.readU64LittleEndian();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        int64_t const Nanos = static_cast<int64_t>(Raw);
        // system_clock 的周期平台相关(MSVC 为 100ns): 显式 duration_cast 收敛
        auto const Duration = std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::nanoseconds{Nanos});
        return SerdeADT{std::chrono::system_clock::time_point{Duration}};
    }
    case TagArray: {
        uint64_t const Count = Reader.readVarint();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        // 每个元素至少 1 字节: 计数大于剩余字节必为恶意/损坏输入
        if (Count > Reader.remaining()) {
            return std::unexpected("binary: array count out of bounds at offset "
                                   + std::to_string(Reader.position()));
        }
        SerdeArray Arr;
        Arr.reserve(static_cast<size_t>(Count));
        for (uint64_t Index = 0; Index < Count; ++Index) {
            std::expected<SerdeADT, std::string> Element = readValue(Reader, Depth + 1);
            if (!Element) {
                return std::unexpected(std::move(Element.error()));
            }
            Arr.push_back(std::move(*Element));
        }
        return SerdeADT{std::move(Arr)};
    }
    case TagObject: {
        uint64_t const FieldCount = Reader.readVarint();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        uint8_t const MetaFlags = Reader.readByte();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        SerdeMetadata Meta;
        if ((MetaFlags & MetaFlagTypeHash) != 0) {
            uint64_t const TypeHash = Reader.readU64LittleEndian();
            if (Reader.hasError()) {
                return std::unexpected(Reader.error());
            }
            Meta.TypeHash = TypeHash;
        }
        if ((MetaFlags & MetaFlagSchemaVersion) != 0) {
            uint64_t const Version = Reader.readVarint();
            if (Reader.hasError()) {
                return std::unexpected(Reader.error());
            }
            if (Version > 0xFFFF'FFFFull) {
                return std::unexpected("binary: schema version out of range at offset "
                                       + std::to_string(Reader.position()));
            }
            Meta.SchemaVersion = static_cast<uint32_t>(Version);
        }
        // 每字段至少 3 字节(键标签 + 键长 + 值标签): 防巨型计数分配
        if (FieldCount > Reader.remaining()) {
            return std::unexpected("binary: object field count out of bounds at offset "
                                   + std::to_string(Reader.position()));
        }
        SerdeObject Object;
        Object.reserve(static_cast<size_t>(FieldCount));
        for (uint64_t Index = 0; Index < FieldCount; ++Index) {
            uint8_t const KeyTag = Reader.readByte();
            if (Reader.hasError()) {
                return std::unexpected(Reader.error());
            }
            if (KeyTag != TagString) {
                return std::unexpected("binary: object key must be string at offset "
                                       + std::to_string(Reader.position() - 1));
            }
            std::span<std::byte const> const KeyBlob = Reader.readBlob();
            if (Reader.hasError()) {
                return std::unexpected(Reader.error());
            }
            std::string Key{stringOfBlob(KeyBlob)};
            std::expected<SerdeADT, std::string> Value = readValue(Reader, Depth + 1);
            if (!Value) {
                return std::unexpected(std::move(Value.error()));
            }
            Object.emplace_back(std::move(Key), std::move(*Value));
        }
        SerdeADT Out{std::move(Object)};
        Out.metadata() = std::move(Meta);
        return Out;
    }
    case TagTagged: {
        std::span<std::byte const> const TagBlob = Reader.readBlob();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        std::string TagText{stringOfBlob(TagBlob)};
        std::expected<SerdeADT, std::string> Inner = readValue(Reader, Depth + 1);
        if (!Inner) {
            return std::unexpected(std::move(Inner.error()));
        }
        Inner->metadata().Tag = std::move(TagText);
        return Inner;
    }
    default: {
        return std::unexpected("binary: unknown tag 0x" + std::to_string(Tag)
                               + " at offset " + std::to_string(Reader.position() - 1));
    }
    }
}
} // namespace detail

// ========================= 后端引擎 =========================

} // namespace infra::serde

namespace infra {

/**
 * @brief 二进制序列化后端(字节接口; 文本接口不支持)。
 * @note 确定性: 同一 SerdeADT 恒产出同一字节序列; 声明序 = 字节序。
 *       与其余引擎一致, 引擎类位于 infra 命名空间(工厂按此查找),
 *       编解码原语位于 infra::serde。
 */
class SerdeBinaryEngine final : public SerdeEngine {
public:
    [[nodiscard]] SerdeADT parse(std::string_view) const override
    {
        throwRuntimeErrorException(std::source_location::current(),
                                   "SerdeBinaryEngine: text interface unsupported, "
                                   "use parseBytes");
    }

    [[nodiscard]] std::string serialize(const SerdeADT &) const override
    {
        throwRuntimeErrorException(std::source_location::current(),
                                   "SerdeBinaryEngine: text interface unsupported, "
                                   "use serializeBytes");
    }

    [[nodiscard]] std::expected<SerdeADT, std::string>
    parseBytes(std::span<std::byte const> Bytes) const override
    {
        serde::BinaryReader Reader{Bytes};
        std::expected<SerdeADT, std::string> Value = serde::detail::readValue(Reader, 0);
        if (!Value) {
            return Value;
        }
        Reader.finish();
        if (Reader.hasError()) {
            return std::unexpected(Reader.error());
        }
        return Value;
    }

    [[nodiscard]] std::expected<std::vector<std::byte>, std::string>
    serializeBytes(const SerdeADT &Adt) const override
    {
        PICTOR_TRY {
            serde::BinaryWriter Writer;
            serde::detail::writeValue(Writer, Adt, 0);
            return std::move(Writer).doTakeBytes();
        }
        PICTOR_CATCH (E) {
            return std::unexpected(E.what());
        }
    }
};

} // namespace infra
