#pragma once
// ============================================================================
// TextureRegistry.hpp — 场景纹理注册表(RGBA8 → 设备纹理)
// ============================================================================
//
// [定位]
//   场景资产(材质贴图等)的命名纹理注册表: 游戏/装配线程经 registerTexture
//   投递"创建 + 上传"请求(仅像素副本, 不触碰设备), 渲染线程帧首 drain
//   落地(创建纹理 + 采样器 + 录制 staging 上传), 与 UIRenderer 的纹理命令
//   通道同一线程契约。waitForTexture 提供一次性启动同步点(渲染线程 drain
//   后唤醒; 材质装配等待贴图就绪)。
//
// [格式] RGBA8; SRGB=true 用 RGBA8_sRGB(颜色贴图), 否则 RGBA8_UNorm。
//   采样器统一 Linear/Linear + Repeat(场景贴图可平铺; Sponza 惯例)。
// [线程契约] registerTexture/waitForTexture 任意线程; drain/invalidate 仅
//   渲染线程(与录制串行)。设备失效时清空已建纹理与 staging(像素副本由
//   调用方重新注册)。

#include <infra/common/Export.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// 前向声明(Rhi.hpp 由 .cpp 引入; 本头只持引用/返回值, 避免把 Vulkan 头
// 拉进包含链 —— 着色器模块扫描对包含序敏感, 公共头保持最薄依赖)。
// 注意: RHI 全部类型位于 namespace pictor::rhi(Rhi.hpp 顶层声明)。
namespace pictor::rhi {
class RDevice;
class RTexture;
class RCommandList;
} // namespace pictor::rhi

namespace pictor::mirfak {

class PICTOR_CORE_API TextureRegistry
{
public:
    explicit TextureRegistry(rhi::RDevice& Device, uint32_t FrameSlots = 2);
    ~TextureRegistry();

    TextureRegistry(TextureRegistry const&) = delete;
    TextureRegistry& operator=(TextureRegistry const&) = delete;

    /**
     * @brief 注册命名纹理(游戏/装配线程; 仅投递像素副本)。
     * @param Name   注册表键(同名重复注册 = 覆盖)
     * @param Width/Height 像素尺寸
     * @param Pixels RGBA8 像素(长度必须 >= Width×Height×4)
     * @param SRGB   true = RGBA8_sRGB(颜色贴图); false = RGBA8_UNorm
     */
    void registerTexture(std::string Name, uint32_t Width, uint32_t Height,
                         std::vector<uint8_t> Pixels, bool SRGB = true);

    /**
     * @brief 等待已注册纹理就绪并返回(一次性启动同步点: 渲染线程 drain
     *        创建完成后唤醒; 超时/失败返回 nullptr)。
     */
    [[nodiscard]] std::shared_ptr<rhi::RTexture>
    waitForTexture(std::string_view Name, double TimeoutSeconds = 5.0);

    /** @brief 立即查询(已就绪返回纹理, 否则 nullptr; 不阻塞)。 */
    [[nodiscard]] std::shared_ptr<rhi::RTexture> find(std::string_view Name) const;

    /**
     * @brief 渲染线程帧首消费注册命令: 创建纹理 + 录制 staging 上传。
     * @param CommandList 本帧命令列表(渲染通道外)
     * @param FrameSlotIndex 帧槽位(与 RhiSystem 槽位对齐的 ring 索引)
     */
    void drain(rhi::RCommandList& CommandList, uint32_t FrameSlotIndex) noexcept;

    /** @brief 设备失效: 清空全部设备纹理与 staging(仅渲染线程调用)。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
};

} // namespace pictor::mirfak
