// ============================================================================
// BasisCompressor.cpp — RGBA8 → ETC1S/UASTC KTX2 实现(libktx basisu 编码器)
// ============================================================================
//
// 编码路径(全部经 libktx, PRIVATE 依赖; ktx.h 不出公共头):
//   ktxTexture2_Create(RGBA8 未压缩, 分配存储)
//   → ktxTexture_SetImageFromMemory(level 0 整层)
//   → ktxTexture2_CompressBasisEx(ETC1S/UASTC LDR 参数)
//   → ktxTexture2_WriteToMemory → ktxTexture2_Destroy
//
// 实现要点:
//   * 尺寸契约: ETC1S 拒绝非 4 倍数边; UASTC 任意 ≥1(basisu 内部边界复制
//     补齐, 解码时按原始尺寸裁回)。
//   * sRGB: 经创建时的 VK_FORMAT_R8G8B8A8_SRGB 注入 DFD 传输函数, libktx
//     据此 set_srgb_options; 产物 DFD 保留该传输函数, 像素值不做转换。
//   * 确定性: threadCount=1 且 UASTC RDO 关闭, 相同输入恒产出相同字节。
//   * UASTC 产物按 KTX2 规范以 supercompressionScheme=NONE + DFD model
//     UASTC 存储(vkFormat=VK_FORMAT_UNDEFINED), ETC1S 则为 KTX_SS_BASIS_LZ。

#include <infra/asset/cooktexture/BasisCompressor.hpp>

#include <ktx.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>

namespace infra::cooktexture {

namespace {

inline constexpr uint32_t VkFormatRgba8Unorm = 37;  // VK_FORMAT_R8G8B8A8_UNORM
inline constexpr uint32_t VkFormatRgba8Srgb = 43;   // VK_FORMAT_R8G8B8A8_SRGB

/** @brief libktx 错误码 → 诊断文本(与 infra::texture 同表)。 */
[[nodiscard]] std::string ktxErrorText(ktx_error_code_e Code) noexcept
{
    switch (Code) {
    case KTX_FILE_DATA_ERROR:       return "file data error";
    case KTX_FILE_OPEN_FAILED:      return "file open failed";
    case KTX_FILE_OVERFLOW:         return "file overflow";
    case KTX_FILE_READ_ERROR:       return "file read error";
    case KTX_FILE_UNEXPECTED_EOF:   return "unexpected eof";
    case KTX_FILE_WRITE_ERROR:      return "file write error";
    case KTX_INVALID_OPERATION:     return "invalid operation";
    case KTX_INVALID_VALUE:         return "invalid value";
    case KTX_NOT_FOUND:             return "not found";
    case KTX_OUT_OF_MEMORY:         return "out of memory";
    case KTX_TRANSCODE_FAILED:      return "transcode failed";
    case KTX_UNKNOWN_FILE_FORMAT:   return "unknown file format";
    case KTX_UNSUPPORTED_FEATURE:   return "unsupported feature";
    default:                        return "error " + std::to_string(static_cast<int>(Code));
    }
}

} // namespace

std::expected<std::vector<std::byte>, std::string>
encodeBasis(ImageBuffer const& Image, BasisEncodeOptions const& Options)
{
    uint64_t const PixelCount = static_cast<uint64_t>(Image.Width) * Image.Height;
    if (Image.Width == 0 || Image.Height == 0
        || Image.Pixels.size() != static_cast<size_t>(PixelCount) * 4) {
        return std::unexpected(
            "basis: 图像尺寸与像素长度不匹配(须为 Width*Height*4 的 RGBA8)");
    }
    if (Options.Mode != EBasisMode::Etc1s && Options.Mode != EBasisMode::Uastc) {
        return std::unexpected("basis: 未知编码模式");
    }
    if (Options.Mode == EBasisMode::Etc1s
        && (Image.Width % 4 != 0 || Image.Height % 4 != 0)) {
        return std::unexpected("basis: etc1s 要求宽高均为 4 的倍数("
            + std::to_string(Image.Width) + "x" + std::to_string(Image.Height)
            + "); 请改用 uastc 或先填充至 4 的倍数");
    }

    // ---- 创建未压缩 RGBA8 纹理(vkFormat 决定 DFD 传输函数: UNORM/SRGB) ----
    ktxTextureCreateInfo CreateInfo{};
    CreateInfo.vkFormat = Options.Srgb ? VkFormatRgba8Srgb : VkFormatRgba8Unorm;
    CreateInfo.baseWidth = Image.Width;
    CreateInfo.baseHeight = Image.Height;
    CreateInfo.baseDepth = 1;
    CreateInfo.numDimensions = 2;
    CreateInfo.numLevels = 1;
    CreateInfo.numLayers = 1;
    CreateInfo.numFaces = 1;
    CreateInfo.isArray = KTX_FALSE;
    CreateInfo.generateMipmaps = KTX_FALSE;

    ktxTexture2* Texture = nullptr;
    ktx_error_code_e Error = ktxTexture2_Create(
        &CreateInfo, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &Texture);
    if (Error != KTX_SUCCESS || !Texture) {
        return std::unexpected("basis: ktx create failed: " + ktxErrorText(Error));
    }
    struct Guard {
        ktxTexture2* Texture;
        ~Guard() { if (Texture) { ktxTexture_Destroy(ktxTexture(Texture)); } }
    } GuardValue{Texture};

    // ---- 载入 level 0 像素(行紧密打包, 尺寸精确匹配) ----
    Error = ktxTexture_SetImageFromMemory(
        ktxTexture(Texture), 0, 0, 0,
        reinterpret_cast<ktx_uint8_t const*>(Image.Pixels.data()),
        static_cast<ktx_size_t>(Image.Pixels.size()));
    if (Error != KTX_SUCCESS) {
        return std::unexpected("basis: ktx set image failed: " + ktxErrorText(Error));
    }

    // ---- basis 超压缩(单线程、RDO 关闭 → 确定性) ----
    ktxBasisParams Params{};
    Params.structSize = sizeof(Params);
    Params.verbose = KTX_FALSE;
    Params.noSSE = KTX_FALSE;
    Params.threadCount = 1;
    if (Options.Mode == EBasisMode::Etc1s) {
        Params.codec = KTX_BASIS_CODEC_ETC1S;
        Params.etc1sCompressionLevel = KTX_ETC1S_DEFAULT_COMPRESSION_LEVEL;
        Params.qualityLevel = std::clamp(Options.Quality, 1u, 255u);
    } else {
        Params.codec = KTX_BASIS_CODEC_UASTC_LDR_4x4;
        // 质量映射: 显式 [0,4] = FASTEST..VERYSLOW; 缺省 128 → DEFAULT(2);
        // 其余 >4 钳制为 4。RDO 保持关闭(更快且保证字节级确定性)。
        uint32_t const UastcLevel = Options.Quality == 128u
            ? static_cast<uint32_t>(KTX_PACK_UASTC_LEVEL_DEFAULT)
            : std::min(Options.Quality, 4u);
        Params.uastcFlags = UastcLevel & KTX_PACK_UASTC_LEVEL_MASK;
    }
    Error = ktxTexture2_CompressBasisEx(Texture, &Params);
    if (Error != KTX_SUCCESS) {
        return std::unexpected("basis: ktx compress failed: " + ktxErrorText(Error));
    }

    // ---- 写出 KTX2 字节 ----
    ktx_uint8_t* Data = nullptr;
    ktx_size_t Size = 0;
    Error = ktxTexture2_WriteToMemory(Texture, &Data, &Size);
    if (Error != KTX_SUCCESS || !Data) {
        return std::unexpected("basis: ktx write failed: " + ktxErrorText(Error));
    }
    std::vector<std::byte> Out(static_cast<size_t>(Size));
    std::memcpy(Out.data(), Data, Size);
    free(Data);
    return Out;
}

} // namespace infra::cooktexture
