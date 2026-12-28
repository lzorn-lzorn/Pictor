//
// Created by Lzorn on 2026/11/20.
//

#ifndef PICTOR_SIMDCONTROLBYTE_H
#define PICTOR_SIMDCONTROLBYTE_H

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#  define PICTOR_HAS_SSE2 1
#  include <emmintrin.h>
#elif defined(__ARM_NEON) || defined(_M_ARM64) || defined(_M_ARM64EC)
#  define PICTOR_HAS_NEON 1
#  include <arm_neon.h>
#else
#  define PICTOR_HAS_SCALAR 1
#endif

namespace infra{
class SIMDControlByte
{
public:
    static constexpr std::size_t  GroupSize = 16;
    static constexpr std::uint8_t EmptyByte = 0xFF;
    using MaskType = std::uint16_t;

    SIMDControlByte() noexcept { std::memset(Bytes, EmptyByte, GroupSize); }

    // @brief 返回与指纹匹配的槽位掩码
    [[nodiscard]] MaskType matchFingerprint(std::uint8_t fingerprint) const noexcept {
#if PICTOR_HAS_SSE2
        const __m128i Vec    = _mm_load_si128(reinterpret_cast<const __m128i*>(Bytes));
        const __m128i Target = _mm_set1_epi8(static_cast<char>(fingerprint));
        return static_cast<MaskType>(_mm_movemask_epi8(_mm_cmpeq_epi8(Vec, Target)));
#elif PICTOR_HAS_NEON
        const uint8x16_t Vec    = vld1q_u8(Bytes);
        const uint8x16_t Target = vdupq_n_u8(fingerprint);
        const uint8x16_t Eq     = vceqq_u8(Vec, Target);  // 0xFF / 0x00
        // 每对字节(2i, 2i+1)的匹配状态压缩进一个字节: vshrn(pairs, 4) 使低 nibble
        // 表示偶字节匹配、高 nibble 表示奇字节匹配, 全程寄存器内完成(无栈中转)。
        const uint8x8_t Nib = vshrn_n_u16(vreinterpretq_u16_u8(Eq), 4);
        const uint8x8_t B0  = vand_u8(Nib, vdup_n_u8(0x0F));                       // 偶字节标志
        const uint8x8_t B1  = vshr_n_u8(Nib, 4);                                   // 奇字节标志
        const uint8x8_t E   = vshr_n_u8(vmvn_u8(vceq_u8(B0, vdup_n_u8(0))), 7);    // 0x01/0x00
        const uint8x8_t O   = vshl_n_u8(vshr_n_u8(vmvn_u8(vceq_u8(B1, vdup_n_u8(0))), 7), 1); // 0x02/0x00
        const uint8x8_t Bits = vorr_u8(E, O);   // 每字节低 2 位 = 对应字节对的匹配标志
        const uint32x2_t W   = vreinterpret_u32_u8(Bits);
        const std::uint64_t X =
            static_cast<std::uint64_t>(vget_lane_u32(W, 0)) |
            (static_cast<std::uint64_t>(vget_lane_u32(W, 1)) << 32);
        // 字节位收集: 乘以 0x8040201008040201 后取高字节, 第 i 字节的 bit0 汇入第 i 位.
        const std::uint64_t EvenBits =
            ((X & 0x0101010101010101ULL) * 0x8040201008040201ULL) >> 56;
        const std::uint64_t OddBits =
            (((X >> 1) & 0x0101010101010101ULL) * 0x8040201008040201ULL) >> 56;
        return static_cast<MaskType>((OddBits << 8) | EvenBits);
#else
        MaskType Mask = 0;
        for (std::size_t i = 0; i < GroupSize; ++i)
            if (Bytes[i] == fingerprint) Mask |= (MaskType{1} << i);
        return Mask;
#endif
    }

    [[nodiscard]] MaskType matchEmpty() const noexcept { return matchFingerprint(EmptyByte); }

    void set(std::size_t index, std::uint8_t value) noexcept { Bytes[index] = value; }
    [[nodiscard]] std::uint8_t get(std::size_t index) const noexcept { return Bytes[index]; }

private:
    alignas(16) std::uint8_t Bytes[GroupSize];
};

} // namespace infra

#endif //PICTOR_SIMDCONTROLBYTE_H
