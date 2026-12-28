// ============================================================================
// ContainerTexture.cpp — KTX1/KTX2/DDS 校验/元数据/basis 转码实现
// ============================================================================
//
// 实现要点:
//   * 魔数自识别: KTX1(«KTX 11»)/KTX2(«KTX 20»)/DDS('DDS ');
//   * KTX 经 libktx 全量解析与校验(PRIVATE 依赖), DDS 自研头解析(见下);
//   * 转码只处理 KTX2: TranscodeBasis → RGBA32 → 写回(产物仍为 KTX2 容器);
//   * 全部路径做像素/字节上限守卫; 失败返回诊断, 不抛出。

#include <infra/asset/texture/ContainerTexture.hpp>

#include <ktx.h>
#include <KHR/khr_df.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace infra::texture{
namespace{
// ---- 魔数 ----
inline constexpr uint8_t  KtxMagic[] = {0xAB, 0x4B, 0x54, 0x58, 0x20}; // «KTX
inline constexpr uint32_t DdsMagic   = 0x20534444u;                    // 'DDS '

inline constexpr uint32_t VkFormatRgba8Unorm = 37; // VK_FORMAT_R8G8B8A8_UNORM
inline constexpr uint32_t VkFormatRgba8Srgb  = 43; // VK_FORMAT_R8G8B8A8_SRGB

/**
 * @brief 是否 UASTC 模型(KTX2 规范: UASTC 经 DFD model 表达, 不设
 *        supercompressionScheme —— 必须按 DFD 判定, 否则 UASTC 产物被
 *        误判为"未超压缩块压缩数据"而拒绝转码/读取)。
 */
[[nodiscard]] bool isUastcModel(ktxTexture2 const* Texture) noexcept {
    if (!Texture->pDfd) {
        return false;
    }
    uint32_t const Model = KHR_DFDVAL(Texture->pDfd + 1, MODEL);
    return Model == KHR_DF_MODEL_UASTC
           || Model == KHR_DF_MODEL_UASTC_HDR_4x4
           || Model == KHR_DF_MODEL_UASTC_HDR_6x6;
}

/** @brief 字节视图 → libktx 的 uint8 视图(ktx_uint8_t = unsigned char)。 */
[[nodiscard]] uint8_t const *asU8(std::span<std::byte const> Bytes) noexcept {
    return reinterpret_cast<uint8_t const *>(Bytes.data());
}

/** @brief 字节视图 → uint8 向量(元数据 Bytes 字段的存储形态)。 */
[[nodiscard]] std::vector<uint8_t> toU8(std::span<std::byte const> Bytes) {
    std::vector<uint8_t> Out(Bytes.size());
    std::transform(Bytes.begin(),
                   Bytes.end(),
                   Out.begin(),
                   [](std::byte B) {
                       return std::to_integer<uint8_t>(B);
                   });
    return Out;
}

[[nodiscard]] std::string vkFormatName(uint32_t Format) noexcept {
    switch (Format) {
        case 37:
            return "VK_FORMAT_R8G8B8A8_UNORM";
        case 43:
            return "VK_FORMAT_R8G8B8A8_SRGB";
        case 44:
            return "VK_FORMAT_B8G8R8A8_UNORM";
        case 50:
            return "VK_FORMAT_B8G8R8A8_SRGB";
        case 92:
            return "VK_FORMAT_ASTC_4x4_UNORM_BLOCK";
        case 131:
            return "VK_FORMAT_BC1_RGB_UNORM_BLOCK";
        case 133:
            return "VK_FORMAT_BC2_UNORM_BLOCK";
        case 134:
            return "VK_FORMAT_BC3_UNORM_BLOCK";
        case 138:
            return "VK_FORMAT_BC4_UNORM_BLOCK";
        case 141:
            return "VK_FORMAT_BC5_UNORM_BLOCK";
        case 143:
            return "VK_FORMAT_BC6H_UFLOAT_BLOCK";
        case 145:
            return "VK_FORMAT_BC7_UNORM_BLOCK";
        default:
            return "VK_FORMAT_" + std::to_string(Format);
    }
}

[[nodiscard]] std::string ktxErrorText(ktx_error_code_e Code) noexcept {
    switch (Code) {
        case KTX_FILE_DATA_ERROR:
            return "file data error";
        case KTX_FILE_OPEN_FAILED:
            return "file open failed";
        case KTX_FILE_OVERFLOW:
            return "file overflow";
        case KTX_FILE_READ_ERROR:
            return "file read error";
        case KTX_FILE_UNEXPECTED_EOF:
            return "unexpected eof";
        case KTX_FILE_WRITE_ERROR:
            return "file write error";
        case KTX_INVALID_OPERATION:
            return "invalid operation";
        case KTX_INVALID_VALUE:
            return "invalid value";
        case KTX_NOT_FOUND:
            return "not found";
        case KTX_OUT_OF_MEMORY:
            return "out of memory";
        case KTX_TRANSCODE_FAILED:
            return "transcode failed";
        case KTX_UNKNOWN_FILE_FORMAT:
            return "unknown file format";
        case KTX_UNSUPPORTED_FEATURE:
            return "unsupported feature";
        default:
            return "error " + std::to_string(static_cast<int>(Code));
    }
}

// ---- KTX(经 libktx) ----

[[nodiscard]] std::expected<ContainerTexture, std::string>
loadKtx(std::span<std::byte const> Bytes, EContainerKind Kind) noexcept {
    ktxTexture*            Texture = nullptr;
    ktx_error_code_e const Error   = ktxTexture_CreateFromMemory(
                                                                 asU8(Bytes),
                                                                 Bytes.size(),
                                                                 KTX_TEXTURE_CREATE_NO_FLAGS,
                                                                 &Texture);
    if (Error != KTX_SUCCESS) {
        return std::unexpected("ktx: " + std::string(ktxErrorText(Error)));
    }
    if (!Texture) {
        return std::unexpected("ktx: texture create failed");
    }

    ContainerTexture Out;
    Out.Kind       = Kind;
    Out.Width      = Texture->baseWidth;
    Out.Height     = Texture->baseHeight;
    Out.Depth      = Texture->baseDepth;
    Out.MipLevels  = Texture->numLevels;
    Out.FaceCount  = Texture->numFaces;
    Out.LayerCount = Texture->numLayers;
    if (Texture->classId == ktxTexture2_c) {
        ktxTexture2* const Texture2 = reinterpret_cast<ktxTexture2 *>(Texture);
        Out.PixelFormat             = Texture2->vkFormat;
        Out.Supercompressed         = Texture2->supercompressionScheme != KTX_SS_NONE
                                      || isUastcModel(Texture2);
        Out.FormatName = vkFormatName(Texture2->vkFormat);
    }
    else {
        ktxTexture1* const Texture1 = reinterpret_cast<ktxTexture1 *>(Texture);
        Out.PixelFormat             = Texture1->glInternalformat;
        Out.FormatName              = "gl:" + std::to_string(Texture1->glInternalformat);
        Out.Supercompressed         = false;
    }
    Out.Bytes = toU8(Bytes);
    ktxTexture_Destroy(Texture);
    return Out;
}

// ---- DDS(自研头解析) ----

[[nodiscard]] uint32_t readU32LE(std::span<std::byte const> S, size_t Off) noexcept {
    return static_cast<uint32_t>(S[Off])
           | (static_cast<uint32_t>(S[Off + 1]) << 8)
           | (static_cast<uint32_t>(S[Off + 2]) << 16)
           | (static_cast<uint32_t>(S[Off + 3]) << 24);
}

[[nodiscard]] bool isBcFormat(uint32_t DxgiFormat) noexcept {
    return DxgiFormat >= 70 && DxgiFormat <= 99;
}

[[nodiscard]] std::string ddsFormatName(uint32_t DxgiFormat) noexcept {
    switch (DxgiFormat) {
        case 2:
            return "dxgi:R32G32B32A32_FLOAT";
        case 10:
            return "dxgi:R16G16B16A16_FLOAT";
        case 28:
            return "dxgi:R8G8B8A8_UNORM";
        case 29:
            return "dxgi:R8G8B8A8_UNORM_SRGB";
        case 41:
            return "dxgi:R32_FLOAT";
        case 54:
            return "dxgi:R16_FLOAT";
        case 61:
            return "dxgi:R8_UNORM";
        case 87:
            return "dxgi:B8G8R8A8_UNORM";
        case 71:
            return "dxgi:BC1_UNORM";
        case 72:
            return "dxgi:BC1_UNORM_SRGB";
        case 74:
            return "dxgi:BC2_UNORM";
        case 75:
            return "dxgi:BC2_UNORM_SRGB";
        case 77:
            return "dxgi:BC3_UNORM";
        case 78:
            return "dxgi:BC3_UNORM_SRGB";
        case 80:
            return "dxgi:BC4_UNORM";
        case 81:
            return "dxgi:BC4_SNORM";
        case 83:
            return "dxgi:BC5_UNORM";
        case 84:
            return "dxgi:BC5_SNORM";
        case 95:
            return "dxgi:BC6H_UF16";
        case 96:
            return "dxgi:BC6H_SF16";
        case 98:
            return "dxgi:BC7_UNORM";
        case 99:
            return "dxgi:BC7_UNORM_SRGB";
        default:
            return "dxgi:" + std::to_string(DxgiFormat);
    }
}

[[nodiscard]] std::expected<ContainerTexture, std::string>
loadDds(std::span<std::byte const> Bytes) noexcept {
    size_t const HeaderSize = 4 + 124;
    if (Bytes.size() < HeaderSize) {
        return std::unexpected("dds: blob too small");
    }
    if (readU32LE(Bytes, 0) != DdsMagic) {
        return std::unexpected("dds: bad magic");
    }
    if (readU32LE(Bytes, 4 + 0) != 124) {
        return std::unexpected("dds: bad header size");
    }
    uint32_t const Height            = readU32LE(Bytes, 4 + 8);
    uint32_t const Width             = readU32LE(Bytes, 4 + 12);
    uint32_t const PitchOrLinearSize = readU32LE(Bytes, 4 + 16);
    uint32_t const Depth             = readU32LE(Bytes, 4 + 20);
    uint32_t const MipMapCount       = readU32LE(Bytes, 4 + 24);
    if (Width == 0 || Height == 0 || Width > 32768 || Height > 32768) {
        return std::unexpected("dds: invalid dimensions");
    }
    size_t const PixelFormatOffset = 4 + 72; // DDS_PIXELFORMAT(头内偏移 72)
    if (readU32LE(Bytes, PixelFormatOffset + 0) != 32) {
        return std::unexpected("dds: bad pixel format size");
    }
    uint32_t const PixelFormatFlags = readU32LE(Bytes, PixelFormatOffset + 4);
    uint32_t const FourCc           = readU32LE(Bytes, PixelFormatOffset + 8);
    uint32_t const Caps2            = readU32LE(Bytes, 4 + 108);

    ContainerTexture Out;
    Out.Kind            = EContainerKind::Dds;
    Out.Width           = Width;
    Out.Height          = Height;
    Out.Depth           = Depth == 0 ? 1 : Depth;
    Out.MipLevels       = MipMapCount == 0 ? 1 : MipMapCount;
    Out.FaceCount       = (Caps2 & 0x200u) != 0 ? 6 : 1;
    Out.LayerCount      = 1;
    Out.Supercompressed = false;
    Out.Bytes           = toU8(Bytes);

    if (FourCc == 0x30315844u) {
        // 'DX10'
        if (Bytes.size() < HeaderSize + 20) {
            return std::unexpected("dds: DX10 header truncated");
        }
        uint32_t const DxgiFormat = readU32LE(Bytes, HeaderSize + 0);
        if (readU32LE(Bytes, HeaderSize + 12) > 65536) {
            return std::unexpected("dds: DX10 array size out of range");
        }
        Out.PixelFormat = DxgiFormat;
        Out.FormatName  = ddsFormatName(DxgiFormat);
    }
    else if (FourCc != 0) {
        char Name[5]{};
        for (int Index = 0; Index < 4; ++Index) {
            Name[Index] = static_cast<char>((FourCc >> (Index * 8)) & 0xFFu);
        }
        Out.PixelFormat = FourCc;
        Out.FormatName  = std::string("fourcc:") + Name;
        if (PitchOrLinearSize == 0 || PitchOrLinearSize > (1u << 30)) {
            return std::unexpected("dds: bad compressed linear size");
        }
        if (Bytes.size() < HeaderSize + PitchOrLinearSize) {
            return std::unexpected("dds: compressed data truncated");
        }
    }
    else {
        if ((PixelFormatFlags & 0x40u) == 0) {
            // DDPF_RGB
            return std::unexpected("dds: uncompressed header lacks RGB flag");
        }
        Out.FormatName = "uncompressed";
        if (PitchOrLinearSize != 0) {
            if (PitchOrLinearSize < Width * 4) {
                return std::unexpected("dds: pitch smaller than width*4");
            }
            uint64_t const Required = static_cast<uint64_t>(PitchOrLinearSize) * Height;
            if (Required > Bytes.size() - HeaderSize) {
                return std::unexpected("dds: pixel data truncated");
            }
        }
    }
    return Out;
}
} // namespace

std::expected<ContainerTexture, std::string>
loadContainerFromMemory(std::span<std::byte const> Bytes) noexcept {
    // 魔数自识别: KTX1/KTX2 前 5 字节同为 «KTX
    if (Bytes.size() >= 12 && Bytes[0] == std::byte{KtxMagic[0]}
        && Bytes[1] == std::byte{KtxMagic[1]} && Bytes[2] == std::byte{KtxMagic[2]}
        && Bytes[3] == std::byte{KtxMagic[3]} && Bytes[4] == std::byte{KtxMagic[4]}) {
        if (Bytes.size() >= 7 && Bytes[5] == std::byte{0x31} && Bytes[6] == std::byte{0x31}) {
            return loadKtx(Bytes, EContainerKind::Ktx1);
        }
        if (Bytes.size() >= 7 && Bytes[5] == std::byte{0x32} && Bytes[6] == std::byte{0x30}) {
            return loadKtx(Bytes, EContainerKind::Ktx2);
        }
        return std::unexpected("container: 无法识别的 KTX 版本");
    }
    if (Bytes.size() >= 4 && readU32LE(Bytes, 0) == DdsMagic) {
        return loadDds(Bytes);
    }
    return std::unexpected("container: 无法识别的容器魔数");
}

std::expected<std::vector<std::byte>, std::string>
transcodeKtxToRgba8(std::span<std::byte const> Bytes, size_t MaxPixels) noexcept {
    auto Loaded = loadContainerFromMemory(Bytes);
    if (!Loaded) {
        return std::unexpected(std::move(Loaded.error()));
    }
    if (Loaded->Kind != EContainerKind::Ktx2) {
        return std::unexpected("ktx: transcode 仅支持 KTX2");
    }
    if (!Loaded->Supercompressed
        && (Loaded->PixelFormat == VkFormatRgba8Unorm
            || Loaded->PixelFormat == VkFormatRgba8Srgb)) {
        // 已是"未超压缩 RGBA8": 语义已满足, 原样返回
        std::vector<std::byte> Out(Bytes.size());
        std::copy(Bytes.begin(), Bytes.end(), Out.begin());
        return Out;
    }
    if (!Loaded->Supercompressed) {
        return std::unexpected("ktx: 非 basis 块压缩数据无法转码(无解码器): "
                               + Loaded->FormatName);
    }
    uint64_t const Pixels = static_cast<uint64_t>(Loaded->Width)
                            * Loaded->Height * Loaded->LayerCount;
    if (Pixels > MaxPixels) {
        return std::unexpected("ktx: 转码后像素数超过上限");
    }

    ktxTexture2*     Texture = nullptr;
    ktx_error_code_e Error   = ktxTexture2_CreateFromMemory(
                                                            asU8(Bytes),
                                                            Bytes.size(),
                                                            KTX_TEXTURE_CREATE_LOAD_IMAGE_DATA_BIT,
                                                            &Texture);
    if (Error != KTX_SUCCESS || !Texture) {
        return std::unexpected("ktx: 转码载入失败: " + std::string(ktxErrorText(Error)));
    }
    struct Guard {
        ktxTexture2* Texture;

        ~Guard() {
            if (Texture) {
                ktxTexture_Destroy(ktxTexture(Texture));
            }
        }
    } GuardValue{Texture};

    Error = ktxTexture2_TranscodeBasis(Texture, KTX_TTF_RGBA32, 0);
    if (Error != KTX_SUCCESS) {
        return std::unexpected("ktx: transcode failed: " + std::string(ktxErrorText(Error)));
    }

    ktx_uint8_t* Data = nullptr;
    ktx_size_t   Size = 0;
    Error             = ktxTexture2_WriteToMemory(Texture, &Data, &Size);
    if (Error != KTX_SUCCESS) {
        return std::unexpected("ktx: 转码写回失败: " + std::string(ktxErrorText(Error)));
    }
    std::vector<std::byte> Out(Size);
    std::memcpy(Out.data(), Data, Size);
    free(Data);
    return Out;
}

std::expected<std::vector<uint8_t>, std::string>
readKtxRgba8Pixels(std::span<std::byte const> Bytes, size_t MaxPixels) noexcept {
    auto Loaded = loadContainerFromMemory(Bytes);
    if (!Loaded) {
        return std::unexpected(std::move(Loaded.error()));
    }
    if (Loaded->Kind != EContainerKind::Ktx2) {
        return std::unexpected("ktx: 像素读取仅支持 KTX2");
    }
    uint64_t const Pixels = static_cast<uint64_t>(Loaded->Width)
                            * Loaded->Height * Loaded->LayerCount;
    if (Pixels > MaxPixels) {
        return std::unexpected("ktx: 像素数超过上限");
    }

    ktxTexture2*     Texture = nullptr;
    ktx_error_code_e Error   = ktxTexture2_CreateFromMemory(
                                                            asU8(Bytes),
                                                            Bytes.size(),
                                                            KTX_TEXTURE_CREATE_LOAD_IMAGE_DATA_BIT,
                                                            &Texture);
    if (Error != KTX_SUCCESS || !Texture) {
        return std::unexpected("ktx: 像素读取载入失败: " + std::string(ktxErrorText(Error)));
    }
    struct Guard {
        ktxTexture2* Texture;

        ~Guard() {
            if (Texture) {
                ktxTexture_Destroy(ktxTexture(Texture));
            }
        }
    } GuardValue{Texture};

    if (Texture->supercompressionScheme != KTX_SS_NONE || isUastcModel(Texture)) {
        Error = ktxTexture2_TranscodeBasis(Texture, KTX_TTF_RGBA32, 0);
        if (Error != KTX_SUCCESS) {
            return std::unexpected("ktx: transcode failed: " + std::string(ktxErrorText(Error)));
        }
    }
    else if (Texture->vkFormat != VkFormatRgba8Unorm
             && Texture->vkFormat != VkFormatRgba8Srgb) {
        return std::unexpected("ktx: 非 RGBA8 块压缩数据无法读取为像素");
    }

    ktx_size_t const     LayerBytes = 4ull * Texture->baseWidth * Texture->baseHeight;
    std::vector<uint8_t> Out(static_cast<size_t>(Pixels * 4), 0);
    for (ktx_uint32_t Layer = 0; Layer < Texture->numLayers; ++Layer) {
        ktx_size_t Offset = 0;
        Error             = ktxTexture_GetImageOffset(ktxTexture(Texture), 0, Layer, 0, &Offset);
        if (Error != KTX_SUCCESS) {
            return std::unexpected("ktx: image offset failed");
        }
        std::copy(ktxTexture_GetData(ktxTexture(Texture)) + Offset,
                  ktxTexture_GetData(ktxTexture(Texture)) + Offset + LayerBytes,
                  Out.begin() + static_cast<size_t>(Layer) * LayerBytes);
    }
    return Out;
}
} // namespace infra::texture
