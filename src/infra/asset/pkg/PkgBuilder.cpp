// ============================================================================
// PkgBuilder.cpp — .pkg 运行时包构建器实现
// ============================================================================

#include <infra/asset/pkg/PkgBuilder.hpp>

#include <algorithm>
#include <numeric>
#include <string>

namespace infra::pkg {

namespace {

/** @brief PAS2 信封魔数(Asset 封装; 校验信封合法并定位 ContentId 槽)。 */
inline constexpr uint32_t PasMagic = 0x32534150u;   // 'PAS2'

/** @brief 条目排序键: Url.hash() 升序, 同哈希按字节字典序(确定性)。 */
struct SortOrder {
    std::vector<std::pair<infra::Url, std::vector<std::byte>>> const& Entries;

    bool operator()(size_t Left, size_t Right) const noexcept
    {
        uint64_t const LeftHash = Entries[Left].first.hash();
        uint64_t const RightHash = Entries[Right].first.hash();
        if (LeftHash != RightHash) {
            return LeftHash < RightHash;
        }
        return Entries[Left].second < Entries[Right].second;
    }
};

} // namespace

std::expected<std::vector<std::byte>, std::string>
buildBundle(PkgBuildInput const& Input, uint32_t EntryCountMax)
{
    // ① 输入守卫: 空输入 / 条目数超限
    if (Input.Entries.empty()) {
        return std::unexpected("pkg: buildBundle: empty input");
    }
    uint32_t const Cap = (EntryCountMax == 0) ? PkgDefaultMaxEntryCount : EntryCountMax;
    if (Input.Entries.size() > Cap) {
        return std::unexpected("pkg: buildBundle: too many entries ("
            + std::to_string(Input.Entries.size()) + " > " + std::to_string(Cap) + ")");
    }

    // ② 确定性排序(稳定排序: 同哈希同内容条目保留原始相对序)
    std::vector<size_t> Order(Input.Entries.size());
    std::iota(Order.begin(), Order.end(), size_t{0});
    std::stable_sort(Order.begin(), Order.end(), SortOrder{Input.Entries});

    // ③ 同哈希不同内容 → 显式拒绝(哈希碰撞下内容冲突不可消歧);
    //    同哈希同内容容忍(两者字节一致, 查找结果等价)
    for (size_t Index = 1; Index < Order.size(); ++Index) {
        auto const& Previous = Input.Entries[Order[Index - 1]];
        auto const& Current = Input.Entries[Order[Index]];
        if (Previous.first.hash() == Current.first.hash()
            && Previous.second != Current.second) {
            return std::unexpected(
                "pkg: buildBundle: duplicate url hash with different content: "
                + std::string(Previous.first.toString()));
        }
    }

    // ④ 入口区: 每段 16B 对齐, 与索引同序; 同步提取索引字段
    struct IndexRecord {
        uint64_t UrlHash;
        uint64_t ContentFastKey;
        uint32_t Offset;
        uint32_t Size;
    };
    std::vector<std::byte> Out;
    std::vector<IndexRecord> Index;
    Index.reserve(Order.size());
    for (size_t OrderIndex : Order) {
        auto const& Entry = Input.Entries[OrderIndex];
        std::vector<std::byte> const& Envelope = Entry.second;
        if (Envelope.size() > 0xFFFF'FFFFull) {
            return std::unexpected("pkg: buildBundle: entry too large: "
                + std::string(Entry.first.toString()));
        }
        // 信封守卫: 至少 40B(魔数 + ContentId 槽), 魔数须为 'PAS2'
        std::span<std::byte const> const EnvelopeView(Envelope);
        if (Envelope.size() < 40 || impl::readU32Le(EnvelopeView, 0) != PasMagic) {
            return std::unexpected("pkg: buildBundle: invalid PAS2 envelope: "
                + std::string(Entry.first.toString()));
        }
        uint64_t const ContentFastKey = impl::readU64Le(EnvelopeView, 32);
        size_t const AlignedOffset =
            (Out.size() + PkgEntryAlignment - 1) & ~(PkgEntryAlignment - 1);
        if (AlignedOffset > 0xFFFF'FFFFull) {
            return std::unexpected("pkg: buildBundle: bundle too large");
        }
        Out.resize(AlignedOffset, std::byte{0});
        uint32_t const Offset = static_cast<uint32_t>(Out.size());
        Out.insert(Out.end(), Envelope.begin(), Envelope.end());
        Index.push_back({Entry.first.hash(), ContentFastKey, Offset,
                         static_cast<uint32_t>(Envelope.size())});
    }
    uint64_t const IndexOffset = Out.size();   // 入口区末尾 = 索引区起点

    // ⑤ 索引区(EntryCount × 24B, 按 UrlHash 升序)
    Out.resize(Out.size() + Index.size() * PkgEntrySize, std::byte{0});
    for (size_t IndexPosition = 0; IndexPosition < Index.size(); ++IndexPosition) {
        std::byte* Slot = Out.data() + static_cast<size_t>(IndexOffset)
                        + IndexPosition * PkgEntrySize;
        impl::writeU64Le(Slot, Index[IndexPosition].UrlHash);
        impl::writeU64Le(Slot + 8, Index[IndexPosition].ContentFastKey);
        impl::writeU32Le(Slot + 16, Index[IndexPosition].Offset);
        impl::writeU32Le(Slot + 20, Index[IndexPosition].Size);
    }

    // ⑥ 文件头(文件末尾 20B)
    Out.resize(Out.size() + PkgHeaderSize, std::byte{0});
    std::byte* Header = Out.data() + Out.size() - PkgHeaderSize;
    impl::writeU32Le(Header, PkgMagic);
    impl::writeU16Le(Header + 4, PkgVersion);
    impl::writeU16Le(Header + 6, PkgFlagsNone);
    impl::writeU32Le(Header + 8, static_cast<uint32_t>(Index.size()));
    impl::writeU64Le(Header + 12, IndexOffset);
    return Out;
}

} // namespace infra::pkg
