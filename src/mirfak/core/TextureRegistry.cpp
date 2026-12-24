// ============================================================================
// TextureRegistry.cpp — 场景纹理注册表实现
// ============================================================================
//
// 线程契约见 TextureRegistry.hpp。实现要点:
//   * 注册命令 = {名称, 尺寸, 像素副本, sRGB}(互斥保护的待处理队列);
//   * drain(渲染线程)按批消费: 创建纹理(RGBA8_sRGB / RGBA8_UNorm +
//     默认采样器 Linear/Repeat)→ 录制 staging 上传(Undefined → CopyDst →
//     ShaderReadOnly, 屏障与 UIRenderer 同款)→ 写入就绪表并唤醒等待方;
//   * staging 按帧槽位 ring: 槽位 fence 退休保证覆写安全, 游标帧内线性
//     分配(一次 drain 重置);
//   * 设备失效: 清空就绪表与 staging(像素副本随命令队列保留? 否 ——
//     命令在 drain 时已消费; 重建由调用方重新 registerTexture)。

#include <mirfak/core/TextureRegistry.hpp>

#include <infra/rhi/Rhi.hpp>   // 完整类型(RDevice/RTexture/描述符; 本 TU 专属)

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pictor::mirfak {

namespace {

inline constexpr uint64_t InvalidStagingOffset = ~0ull;

/** @brief 待创建命令(游戏线程 → 渲染线程)。 */
struct TextureCreateCommand {
    std::string Name;
    uint32_t Width{0};
    uint32_t Height{0};
    std::vector<uint8_t> Pixels;   // RGBA8
    bool SRGB{true};
};

struct StagingSlot {
    std::shared_ptr<rhi::RBuffer> Buffer;
    uint8_t* Mapped{nullptr};
    uint64_t Capacity{0};
    uint64_t Cursor{0};   // 帧内线性分配游标(drain 起始复位)
};

} // namespace

struct TextureRegistry::Impl
{
    explicit Impl(rhi::RDevice& InDevice, uint32_t InFrameSlots)
        : Device(&InDevice), FrameSlots(std::max(InFrameSlots, 1u))
    {
        Staging.resize(FrameSlots);
    }

    rhi::RDevice* Device{nullptr};
    uint32_t FrameSlots{2};

    // ---- 跨线程通道(注册命令 + 就绪表共用一把锁; 渲染线程 drain 后唤醒) ----
    std::mutex Mutex;
    std::condition_variable Cv;
    std::vector<TextureCreateCommand> Pending;
    std::unordered_map<std::string, std::shared_ptr<rhi::RTexture>> Ready;

    // ---- 渲染线程独占 ----
    std::vector<StagingSlot> Staging;

    /** @brief 设备纹理描述符(与 UIRenderer 的 UI 纹理同款, 采样器改 Repeat)。 */
    [[nodiscard]] rhi::TextureDescriptor makeDescriptor(uint32_t Width, uint32_t Height,
                                                       bool SRGB, std::string_view DebugName) const
    {
        rhi::TextureDescriptor Desc;
        Desc.Image.Format       = SRGB ? rhi::EFormat::RGBA8_sRGB : rhi::EFormat::RGBA8_UNorm;
        Desc.Image.Dimension    = rhi::EImageDimension::Texture2D;
        Desc.Image.Width        = Width;
        Desc.Image.Height       = Height;
        Desc.Image.Depth        = 1;
        Desc.Image.MipLevels    = 1;
        Desc.Image.ArrayLayers  = 1;
        Desc.Image.Samples      = rhi::ESampleCount::Count1;
        Desc.Image.Usage        = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
                                | rhi::EImageUsage_t::TransferDst;
        Desc.Image.SharingMode  = rhi::ESharingMode::Exclusive;
        Desc.Image.Tiling       = rhi::EImageTiling::Optimal;
        Desc.Image.MemoryUsage  = rhi::EMemoryUsage::GPUOnly;
        Desc.Sampler.MinFilter  = rhi::EFilterMode::Linear;
        Desc.Sampler.MagFilter  = rhi::EFilterMode::Linear;
        Desc.Sampler.MipFilter  = rhi::EFilterMode::Linear;
        Desc.Sampler.AddressU   = rhi::ESamplerAddressMode::Repeat;
        Desc.Sampler.AddressV   = rhi::ESamplerAddressMode::Repeat;
        Desc.Sampler.AddressW   = rhi::ESamplerAddressMode::Repeat;
        Desc.DebugName          = DebugName;
        return Desc;
    }

    /** @brief staging 拷贝, 返回区间偏移(失败 = InvalidStagingOffset)。 */
    uint64_t stagePixels(uint32_t SlotIndex, std::span<uint8_t const> Pixels)
    {
        if (SlotIndex >= Staging.size()) {
            return InvalidStagingOffset;
        }
        StagingSlot& S = Staging[SlotIndex];
        uint64_t const Aligned = (static_cast<uint64_t>(Pixels.size()) + 15) / 16 * 16;
        uint64_t const Need = S.Cursor + Aligned;
        if (!S.Buffer || S.Capacity < Need) {
            uint64_t const NewCap = std::max<uint64_t>(S.Capacity * 2,
                                                       std::max<uint64_t>(Need, 1ull << 20));
            rhi::BufferDescriptor Desc;
            Desc.Size               = NewCap;
            Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferSrc);
            Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName          = "SceneTexStaging";
            std::shared_ptr<rhi::RBuffer> Buffer = Device->createBuffer(Desc);
            if (!Buffer) {
                return InvalidStagingOffset;
            }
            void* Mapped = Buffer->map();
            if (!Mapped) {
                return InvalidStagingOffset;
            }
            S.Buffer   = std::move(Buffer);
            S.Mapped   = static_cast<uint8_t*>(Mapped);
            S.Capacity = NewCap;
        }
        S.Cursor = (S.Cursor + 15) / 16 * 16;
        if (!Pixels.empty() && S.Mapped != nullptr) {
            std::memcpy(S.Mapped + S.Cursor, Pixels.data(), Pixels.size());
        }
        uint64_t const Offset = S.Cursor;
        S.Cursor += Aligned;
        return Offset;
    }
};

TextureRegistry::TextureRegistry(rhi::RDevice& Device, uint32_t FrameSlots)
    // 注: 成员 Impl 与嵌套类型 Impl 同名, TextureRegistry::Impl 在类作用域内
    // 解析为数据成员; 经 decltype(成员)::element_type 取嵌套类型(与
    // RenderBackend.cpp 同约定)。
    : Impl(std::make_unique<decltype(Impl)::element_type>(Device, FrameSlots))
{
}

TextureRegistry::~TextureRegistry() = default;

void TextureRegistry::registerTexture(std::string Name, uint32_t Width, uint32_t Height,
                                      std::vector<uint8_t> Pixels, bool SRGB)
{
    if (!Impl->Device || Width == 0 || Height == 0
        || Pixels.size() < static_cast<size_t>(Width) * Height * 4) {
        return;
    }
    TextureCreateCommand Cmd;
    Cmd.Name = std::move(Name);
    Cmd.Width = Width;
    Cmd.Height = Height;
    Cmd.Pixels = std::move(Pixels);
    Cmd.SRGB = SRGB;
    {
        std::lock_guard Lock(Impl->Mutex);
        Impl->Pending.push_back(std::move(Cmd));
    }
}

std::shared_ptr<rhi::RTexture> TextureRegistry::waitForTexture(std::string_view Name,
                                                               double TimeoutSeconds)
{
    std::unique_lock Lock(Impl->Mutex);
    bool const Ready = Impl->Cv.wait_for(Lock, std::chrono::duration<double>(TimeoutSeconds),
                                         [&] { return Impl->Ready.find(std::string(Name))
                                                       != Impl->Ready.end(); });
    if (!Ready) {
        return nullptr;
    }
    return Impl->Ready.at(std::string(Name));
}

std::shared_ptr<rhi::RTexture> TextureRegistry::find(std::string_view Name) const
{
    std::lock_guard Lock(Impl->Mutex);
    auto const It = Impl->Ready.find(std::string(Name));
    return It == Impl->Ready.end() ? nullptr : It->second;
}

void TextureRegistry::drain(rhi::RCommandList& CommandList, uint32_t FrameSlotIndex) noexcept
{
    // 帧内 staging 游标复位(一次 drain 一帧; 槽位 fence 退休保证覆写安全)。
    if (FrameSlotIndex < Impl->Staging.size()) {
        Impl->Staging[FrameSlotIndex].Cursor = 0;
    }

    std::vector<TextureCreateCommand> Batch;
    {
        std::lock_guard Lock(Impl->Mutex);
        Batch.swap(Impl->Pending);
    }
    for (TextureCreateCommand& Cmd : Batch) {
        std::shared_ptr<rhi::RTexture> Texture = Impl->Device->createTexture(
            Impl->makeDescriptor(Cmd.Width, Cmd.Height, Cmd.SRGB, Cmd.Name + "_texture"));
        if (!Texture || !Texture->getImageView() || !Texture->getSampler()) {
            continue;
        }
        uint64_t const Offset = Impl->stagePixels(FrameSlotIndex, Cmd.Pixels);
        if (Offset == InvalidStagingOffset || !Impl->Staging[FrameSlotIndex].Buffer) {
            continue;
        }
        // Undefined → CopyDst → 上传 → ShaderReadOnly。
        rhi::ImageBarrier ToCopyDst{
            Texture->getImage(), rhi::EResourceState::Undefined, rhi::EResourceState::CopyDst,
            {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopyDst, 1));
        rhi::BufferImageCopyRegion Region;
        Region.BufferOffset      = Offset;
        Region.BufferRowLength   = 0;   // 紧密排列
        Region.BufferImageHeight = 0;
        Region.Image             = {rhi::EImageAspect::Color, 0, 1, 0, 1};
        Region.ImageOffset       = {0, 0, 0};
        Region.ImageExtent       = {Cmd.Width, Cmd.Height, 1};
        CommandList.copyBufferToImage(Impl->Staging[FrameSlotIndex].Buffer, Texture->getImage(),
                                      std::span<rhi::BufferImageCopyRegion const>(&Region, 1));
        rhi::ImageBarrier ToRead{
            Texture->getImage(), rhi::EResourceState::CopyDst, rhi::EResourceState::ShaderReadOnly,
            {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));

        {
            std::lock_guard Lock(Impl->Mutex);
            Impl->Ready[Cmd.Name] = std::move(Texture);
        }
    }
    if (!Batch.empty()) {
        Impl->Cv.notify_all();
    }
}

void TextureRegistry::invalidateDeviceResources() noexcept
{
    std::lock_guard Lock(Impl->Mutex);
    Impl->Ready.clear();
    Impl->Pending.clear();
    for (StagingSlot& S : Impl->Staging) {
        S.Buffer.reset();
        S.Mapped = nullptr;
        S.Capacity = 0;
        S.Cursor = 0;
    }
}

} // namespace pictor::mirfak
