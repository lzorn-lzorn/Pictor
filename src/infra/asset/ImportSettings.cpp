// ============================================================================
// ImportSettings.cpp — 设置的规范序列化与哈希
// ============================================================================

#include <infra/asset/ImportSettings.hpp>

#include <infra/math/Hash.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>

#include <algorithm>
#include <vector>

namespace infra::asset {

uint64_t ImportSettings::contentHash() const noexcept
{
    // 规范字节流: 'S' 'E' 'T' '3' 标签 → u32 LE Version → u8 KeepSourceBytes
    // → u8 TextureMode → 平台文本 → 0x00 → 分域类型化设置条目(按 Key 升序,
    // 每条: key 文本 + 0xFF + serde 二进制值 + 0xFF)。字段间结构固定,
    // 任何字段取值变化都改变字节流; 标签与 Version 联动(新增字段必须递增)。
    std::vector<uint8_t> Canonical;
    Canonical.reserve(64 + Platform.size());
    Canonical.push_back('S');
    Canonical.push_back('E');
    Canonical.push_back('T');
    Canonical.push_back('3');
    for (int Shift = 0; Shift < 32; Shift += 8) {
        Canonical.push_back(static_cast<uint8_t>((Version >> Shift) & 0xFFu));
    }
    Canonical.push_back(KeepSourceBytes ? 1 : 0);
    Canonical.push_back(static_cast<uint8_t>(TextureMode));
    Canonical.insert(Canonical.end(),
                     reinterpret_cast<uint8_t const*>(Platform.data()),
                     reinterpret_cast<uint8_t const*>(Platform.data() + Platform.size()));
    Canonical.push_back(0);

    // 类型化设置条目: 键序规范化(挂载顺序不参与哈希), 值经二进制后端编码
    SerdeEngine* const BinaryEngine = getEngineFor(ESerdeBackend::Binary);
    std::vector<TypedSettingEntry const*> Entries;
    Entries.reserve(Extra.size());
    for (TypedSettingEntry const& Entry : Extra) {
        Entries.push_back(&Entry);
    }
    std::sort(Entries.begin(), Entries.end(),
              [](TypedSettingEntry const* Left, TypedSettingEntry const* Right) {
                  return Left->Key < Right->Key;
              });
    for (TypedSettingEntry const* Entry : Entries) {
        Canonical.insert(Canonical.end(),
                         reinterpret_cast<uint8_t const*>(Entry->Key.data()),
                         reinterpret_cast<uint8_t const*>(Entry->Key.data()) + Entry->Key.size());
        Canonical.push_back(0xFF);
        if (BinaryEngine) {
            std::expected<std::vector<std::byte>, std::string> const Blob =
                BinaryEngine->serializeBytes(Entry->Value);
            if (Blob) {
                Canonical.insert(Canonical.end(),
                                 reinterpret_cast<uint8_t const*>(Blob->data()),
                                 reinterpret_cast<uint8_t const*>(Blob->data()) + Blob->size());
            } else {
                Canonical.push_back(0xEE);   // 编码失败标记(仍入哈希, 确定性)
            }
        } else {
            Canonical.push_back(0xEE);
        }
        Canonical.push_back(0xFF);
    }
    return infra::hash::fnv1a64(Canonical.data(), Canonical.size());
}

} // namespace infra::asset
