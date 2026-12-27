// ============================================================================
// PkgReader.cpp — .pkg 运行时包读取器实现
// ============================================================================

#include <infra/asset/pkg/PkgReader.hpp>

#include <fstream>
#include <string>
#include <utility>

namespace infra::pkg {

namespace {

/** @brief u64 十六进制诊断文本(16 位大写, 前缀 0x)。 */
[[nodiscard]] std::string hexU64(uint64_t Value)
{
    static constexpr char Digits[] = "0123456789ABCDEF";
    std::string Out(16, '0');
    for (size_t Index = 0; Index < 16; ++Index) {
        Out[15 - Index] = Digits[(Value >> (Index * 4)) & 0xFu];
    }
    return "0x" + Out;
}

} // namespace

PkgReader::PkgReader(std::vector<std::byte> Bytes) noexcept
    : BytesValue(std::move(Bytes))
{
}

std::expected<PkgReader, std::string> PkgReader::openFile(std::string_view Path)
{
    std::string const FilePath(Path);
    std::ifstream Stream(FilePath, std::ios::binary | std::ios::ate);
    if (!Stream) {
        return std::unexpected("pkg: cannot open file: " + FilePath);
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected("pkg: cannot size file: " + FilePath);
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char*>(Bytes.data()), Size)) {
        return std::unexpected("pkg: read failed: " + FilePath);
    }
    return openMemory(std::move(Bytes));
}

std::expected<PkgReader, std::string> PkgReader::openMemory(std::vector<std::byte> Bytes)
{
    return validate(std::move(Bytes));
}

std::expected<PkgReader, std::string>
PkgReader::validate(std::vector<std::byte> Bytes) noexcept
{
    // ① 文件至少能容纳文件头(20B, 位于文件末尾)
    if (Bytes.size() < PkgHeaderSize) {
        return std::unexpected(
            "pkg: file too small (" + std::to_string(Bytes.size()) + " bytes)");
    }
    std::span<std::byte const> const View(Bytes);
    size_t const HeaderPos = Bytes.size() - PkgHeaderSize;

    uint32_t const Magic = impl::readU32Le(View, HeaderPos);
    if (Magic != PkgMagic) {
        return std::unexpected("pkg: bad magic");
    }
    uint16_t const Version = impl::readU16Le(View, HeaderPos + 4);
    if (Version != PkgVersion) {
        return std::unexpected("pkg: unsupported version " + std::to_string(Version));
    }
    uint16_t const Flags = impl::readU16Le(View, HeaderPos + 6);
    if (Flags != PkgFlagsNone) {
        return std::unexpected("pkg: unsupported flags");
    }
    uint32_t const EntryCount = impl::readU32Le(View, HeaderPos + 8);
    uint64_t const IndexOffset = impl::readU64Le(View, HeaderPos + 12);

    // ② 索引界: 索引区必须恰好填满 [IndexOffset, 文件头) 之间
    uint64_t const PayloadAreaEnd = static_cast<uint64_t>(Bytes.size() - PkgHeaderSize);
    if (IndexOffset > PayloadAreaEnd) {
        return std::unexpected("pkg: index offset out of bounds");
    }
    uint64_t const IndexEnd = IndexOffset + static_cast<uint64_t>(EntryCount) * PkgEntrySize;
    if (IndexEnd != PayloadAreaEnd) {
        return std::unexpected("pkg: index bounds mismatch");
    }

    // ③ 逐条校验: 按 UrlHash 升序 + 条目界内(入口区 = [0, IndexOffset))
    uint64_t PreviousHash = 0;
    for (uint32_t Index = 0; Index < EntryCount; ++Index) {
        size_t const Slot = static_cast<size_t>(IndexOffset)
                          + static_cast<size_t>(Index) * PkgEntrySize;
        uint64_t const UrlHash = impl::readU64Le(View, Slot);
        uint32_t const Offset = impl::readU32Le(View, Slot + 16);
        uint32_t const Size = impl::readU32Le(View, Slot + 20);
        if (Index > 0 && UrlHash < PreviousHash) {
            return std::unexpected(
                "pkg: index not sorted at entry " + std::to_string(Index));
        }
        if (Offset > IndexOffset || static_cast<uint64_t>(Size) > IndexOffset - Offset) {
            return std::unexpected(
                "pkg: entry " + std::to_string(Index) + " out of bounds");
        }
        PreviousHash = UrlHash;
    }

    // ④ 校验通过: 接管字节
    PkgReader Reader(std::move(Bytes));
    Reader.EntryCount = EntryCount;
    Reader.IndexOffset = IndexOffset;
    return Reader;
}

PkgEntry PkgReader::readEntry(uint32_t Index) const noexcept
{
    size_t const Slot = static_cast<size_t>(IndexOffset)
                      + static_cast<size_t>(Index) * PkgEntrySize;
    std::span<std::byte const> const View(BytesValue);
    PkgEntry Entry;
    Entry.UrlHash = impl::readU64Le(View, Slot);
    Entry.ContentFastKey = impl::readU64Le(View, Slot + 8);
    Entry.Offset = impl::readU32Le(View, Slot + 16);
    Entry.Size = impl::readU32Le(View, Slot + 20);
    return Entry;
}

bool PkgReader::hasEntry(uint64_t UrlHash) const noexcept
{
    if (EntryCount == 0) {
        return false;
    }
    std::span<std::byte const> const View(BytesValue);
    uint32_t Low = 0;
    uint32_t High = EntryCount;
    while (Low < High) {
        uint32_t const Mid = Low + (High - Low) / 2;
        size_t const Slot = static_cast<size_t>(IndexOffset)
                          + static_cast<size_t>(Mid) * PkgEntrySize;
        if (impl::readU64Le(View, Slot) < UrlHash) {
            Low = Mid + 1;
        } else {
            High = Mid;
        }
    }
    if (Low >= EntryCount) {
        return false;
    }
    size_t const Slot = static_cast<size_t>(IndexOffset)
                      + static_cast<size_t>(Low) * PkgEntrySize;
    return impl::readU64Le(View, Slot) == UrlHash;
}

std::optional<infra::asset::EAssetType>
PkgReader::findEntryType(infra::Url const& InUrl) const noexcept
{
    if (EntryCount == 0) {
        return std::nullopt;
    }
    uint64_t const Target = InUrl.hash();
    std::span<std::byte const> const View(BytesValue);
    uint32_t Low = 0;
    uint32_t High = EntryCount;
    while (Low < High) {
        uint32_t const Mid = Low + (High - Low) / 2;
        size_t const Slot = static_cast<size_t>(IndexOffset)
                          + static_cast<size_t>(Mid) * PkgEntrySize;
        if (impl::readU64Le(View, Slot) < Target) {
            Low = Mid + 1;
        } else {
            High = Mid;
        }
    }
    if (Low >= EntryCount) {
        return std::nullopt;
    }
    size_t const Slot = static_cast<size_t>(IndexOffset)
                      + static_cast<size_t>(Low) * PkgEntrySize;
    if (impl::readU64Le(View, Slot) != Target) {
        return std::nullopt;
    }
    // 信封头 +8 = u32 类别; 校验期已保证条目界内且 ≥ 40B(PAS2 信封守卫在构建期,
    // 读取期以 Offset/Size 界内为前提, +8 读取安全)
    uint32_t const Offset = impl::readU32Le(View, Slot + 16);
    return static_cast<infra::asset::EAssetType>(impl::readU32Le(View, Offset + 8));
}

std::expected<std::vector<std::byte>, std::string>
PkgReader::findEntry(infra::Url const& InUrl)
{
    uint64_t const Target = InUrl.hash();
    std::span<std::byte const> const View(BytesValue);
    // 二分: 第一个 UrlHash >= Target 的位置
    uint32_t Low = 0;
    uint32_t High = EntryCount;
    while (Low < High) {
        uint32_t const Mid = Low + (High - Low) / 2;
        size_t const Slot = static_cast<size_t>(IndexOffset)
                          + static_cast<size_t>(Mid) * PkgEntrySize;
        if (impl::readU64Le(View, Slot) < Target) {
            Low = Mid + 1;
        } else {
            High = Mid;
        }
    }
    if (Low >= EntryCount || impl::readU64Le(
            View, static_cast<size_t>(IndexOffset)
                + static_cast<size_t>(Low) * PkgEntrySize) != Target) {
        return std::unexpected(
            "pkg: entry not found: " + std::string(InUrl.toString()));
    }
    PkgEntry const Entry = readEntry(Low);
    std::vector<std::byte> Out(
        View.begin() + Entry.Offset, View.begin() + Entry.Offset + Entry.Size);
    return Out;
}

std::expected<std::vector<std::byte>, std::string>
PkgReader::findEntryByFastKey(uint64_t ContentFastKey)
{
    std::span<std::byte const> const View(BytesValue);
    for (uint32_t Index = 0; Index < EntryCount; ++Index) {
        PkgEntry const Entry = readEntry(Index);
        if (Entry.ContentFastKey != ContentFastKey) {
            continue;
        }
        std::vector<std::byte> Out(
            View.begin() + Entry.Offset, View.begin() + Entry.Offset + Entry.Size);
        return Out;
    }
    return std::unexpected(
        "pkg: entry not found by fast key: " + hexU64(ContentFastKey));
}

} // namespace infra::pkg
