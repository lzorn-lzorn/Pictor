#pragma once
// ============================================================================
// ContainerTexture.hpp — 容器纹理中间表示: KTX1/KTX2/DDS(infra/asset/texture 模块)
// ============================================================================
//
// [定位]
//   "容器纹理" = 头 + 原始块/像素数据的纹理封装(KTX2 另有 basis 超压缩层)。
//   三种容器的解码产物元数据同构(维度/mip/面/层/像素格式/超压缩 + 原始字节),
//   故统一为单一中间表示, 引擎内流通与缓存键只认它, 不感知具体容器。
//
// [职责边界]
//   本模块只做结构校验 + 元数据提取 + basis 转码, 不做 GPU 上传(渲染端)
//   与块解码(BC7/ASTC 解码器另立; 见 transcodeKtxToRgba8 的限制)。
//   libktx 为 PRIVATE 依赖(ktx.h 不出公共头, 与 PlatformFont 同模式)。
//
// [线程契约] 冷路径纯函数, 任意线程可读; 失败返回诊断信息。

#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::texture{
/** @brief 容器类别。 */
enum class EContainerKind : uint8_t {
    Unknown = 0,
    Ktx1, // «KTX 11» 旧版容器
    Ktx2, // 新版容器(支持 basis 超压缩)
    Dds,  // DirectDraw Surface 容器
};

/** @brief 校验后的容器纹理视图(元数据 + 原始字节, 透传负载)。 */
struct PICTOR_CORE_API ContainerTexture {
    EContainerKind       Kind{EContainerKind::Unknown};
    uint32_t             Width{0};
    uint32_t             Height{0};
    uint32_t             Depth{0};
    uint32_t             MipLevels{0};
    uint32_t             FaceCount{0};
    uint32_t             LayerCount{0};
    uint32_t             PixelFormat{0};         // KTX2: VkFormat; KTX1: glInternalFormat; DDS: DXGI/FourCC
    bool                 Supercompressed{false}; // basis 超压缩(仅 KTX2)
    std::string          FormatName;             // 诊断文本
    std::vector<uint8_t> Bytes;                  // 原始容器字节(与输入一致)
};

/**
 * @brief 从内存做容器自识别(魔数)+ 结构校验 + 元数据提取; 失败返回诊断。
 * @note 成功时 Bytes 与入参逐字节一致(无变换)。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<ContainerTexture, std::string>
loadContainerFromMemory(std::span<std::byte const> Bytes) noexcept;

/**
 * @brief 转码为"非超压缩 RGBA8"的 KTX2 字节:
 *   * basis 超压缩 KTX2 → 转码 RGBA8 后重写容器;
 *   * 已是未超压缩 RGBA8 的 KTX2 → 原样返回(语义已满足);
 *   * KTX1/DDS 或块压缩(BC7/ASTC 等)非 basis 数据 → Unsupported(无解码器)。
 * @param MaxPixels 像素总数上限(防解压炸弹; 超限返回错误)。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
transcodeKtxToRgba8(std::span<std::byte const> Bytes, size_t MaxPixels) noexcept;

/**
 * @brief 读取 KTX2 的 RGBA8 像素(basis 先转码; 供 CPU 上传/测试用)。
 * @return 像素字节(长度 = Width * Height * LayerCount * 4)。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<uint8_t>, std::string>
readKtxRgba8Pixels(std::span<std::byte const> Bytes, size_t MaxPixels) noexcept;

/** @brief 容器类别诊断文本。 */
[[nodiscard]] constexpr std::string_view containerKindName(EContainerKind Kind) noexcept {
    using namespace std::string_view_literals;
    switch (Kind) {
        case EContainerKind::Ktx1:
            return "ktx1"sv;
        case EContainerKind::Ktx2:
            return "ktx2"sv;
        case EContainerKind::Dds:
            return "dds"sv;
        default:
            return "unknown"sv;
    }
}
} // namespace infra::texture
