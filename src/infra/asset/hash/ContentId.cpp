// ============================================================================
// ContentId.cpp — BLAKE3-256 内容身份实现
// ============================================================================

#include <infra/asset/hash/ContentId.hpp>

#include <blake3.h>

namespace infra::asset {

ContentId ContentId::compute(std::span<std::byte const> In) noexcept
{
    ContentId Result;
    blake3_hasher Hasher;
    blake3_hasher_init(&Hasher);
    blake3_hasher_update(&Hasher, In.data(), In.size());
    blake3_hasher_finalize(&Hasher, Result.Bytes.data(), Result.Bytes.size());
    return Result;
}

bool ContentId::isValid() const noexcept
{
    for (uint8_t const Byte : Bytes) {
        if (Byte != 0) {
            return true;
        }
    }
    return false;
}

uint64_t ContentId::fastKey() const noexcept
{
    uint64_t Key = 0;
    for (uint32_t Index = 0; Index < 8; ++Index) {
        Key |= static_cast<uint64_t>(Bytes[Index]) << (Index * 8);
    }
    return Key;
}

std::string ContentId::hex() const
{
    static constexpr char Digits[] = "0123456789abcdef";
    std::string Out(Bytes.size() * 2, '0');
    for (size_t Index = 0; Index < Bytes.size(); ++Index) {
        Out[Index * 2] = Digits[Bytes[Index] >> 4];
        Out[Index * 2 + 1] = Digits[Bytes[Index] & 0x0Fu];
    }
    return Out;
}

} // namespace infra::asset
