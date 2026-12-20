// ============================================================================
// ImportSettings.cpp — 设置的规范序列化与哈希
// ============================================================================

#include <infra/asset/ImportSettings.hpp>

#include <infra/math/Hash.hpp>

#include <vector>

namespace infra::asset {

uint64_t ImportSettings::contentHash() const noexcept
{
    // 规范字节流: 'S' 'E' 'T' '2' 标签 → u32 LE Version → u8 KeepSourceBytes
    // → u8 TextureMode → 平台文本 → 0x00 终止。字段间结构固定, 任何字段
    // 取值变化都改变字节流; 标签与 Version 联动(新增字段必须递增版本)。
    std::vector<uint8_t> Canonical;
    Canonical.reserve(24 + Platform.size());
    Canonical.push_back('S');
    Canonical.push_back('E');
    Canonical.push_back('T');
    Canonical.push_back('2');
    for (int Shift = 0; Shift < 32; Shift += 8) {
        Canonical.push_back(static_cast<uint8_t>((Version >> Shift) & 0xFFu));
    }
    Canonical.push_back(KeepSourceBytes ? 1 : 0);
    Canonical.push_back(static_cast<uint8_t>(TextureMode));
    Canonical.insert(Canonical.end(),
                     reinterpret_cast<uint8_t const*>(Platform.data()),
                     reinterpret_cast<uint8_t const*>(Platform.data() + Platform.size()));
    Canonical.push_back(0);
    return infra::hash::fnv1a64(Canonical.data(), Canonical.size());
}

} // namespace infra::asset
