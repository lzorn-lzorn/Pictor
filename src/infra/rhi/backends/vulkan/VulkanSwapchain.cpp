// VulkanSwapchain.cpp — 交换链实现(代际/状态机/主动 extent 比对/HDR).

#include "VulkanSwapchain.hpp"
#include "VulkanDevice.hpp"
#include "VulkanWSI.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

VulkanSwapchain::VulkanSwapchain(VulkanDevice *InDevice, const SwapchainDescriptor &InDesc)
    : Device(InDevice), Context(InDevice->context()), Desc(InDesc), Surface(Context->Surface) {    if (!Surface) {
        throw std::logic_error("VulkanSwapchain: 需要已初始化的呈现 surface");
    }
    if (Desc.MinImageCount == 0) {
        throw std::invalid_argument("VulkanSwapchain: 图像数不能为 0");
    }
    if (Desc.Width != 0 && Desc.Height != 0) {
        create(nullptr);
    }
}

VulkanSwapchain::~VulkanSwapchain() {
    // 呈现完成在图形时间线域外: 等呈现队列空闲是证明 WSI 二元等待已被消费的窄同步
    (void)retirePresentGeneration();
    releaseImages();
    Handle = nullptr;
}

RDevice &VulkanSwapchain::getDevice() const noexcept {
    return *Device;
}

const std::shared_ptr<RImage> &VulkanSwapchain::getImage(uint32_t Index) const {
    if (Index >= Images.size()) {
        throw std::out_of_range("VulkanSwapchain::getImage: 索引越界");
    }
    return Images[Index];
}

const std::shared_ptr<RImageView> &VulkanSwapchain::getImageView(uint32_t Index) const {
    if (Index >= Views.size()) {
        throw std::out_of_range("VulkanSwapchain::getImageView: 索引越界");
    }
    return Views[Index];
}

void VulkanSwapchain::recordStatus(ESwapchainStatus NewStatus) noexcept {
    Status.store(NewStatus, std::memory_order_relaxed);
    if (NewStatus == ESwapchainStatus::DeviceLost) {
        Context->markDeviceLost();
    }
}

ESwapchainStatus VulkanSwapchain::getStatus() const noexcept {
    if (Context->isDeviceLost()) return ESwapchainStatus::DeviceLost;
    if (!Surface || Surface != Context->Surface) return ESwapchainStatus::SurfaceLost;
    const auto Persistent = Status.load(std::memory_order_relaxed);
    if (Persistent == ESwapchainStatus::SurfaceLost || Persistent == ESwapchainStatus::DeviceLost) {
        return Persistent;
    }
    // 主动探测 surface 能力(捕捉丢失)
    vk::SurfaceCapabilitiesKHR Capabilities{};
    try {
        Capabilities = Context->PhysicalDevices[Device->adapterIndex()].getSurfaceCapabilitiesKHR(*Surface->Handle);
    } catch (const vk::SystemError &Error) {
        const auto Result = vulkan_wsi::resultFromSystemError(Error);
        if (const auto Mapped = vulkan_wsi::mapStatus(Result)) {
            if (*Mapped == ESwapchainStatus::DeviceLost) Context->markDeviceLost();
            if (*Mapped == ESwapchainStatus::SurfaceLost || *Mapped == ESwapchainStatus::DeviceLost) {
                Status.store(*Mapped, std::memory_order_relaxed);
            }
            return *Mapped;
        }
        return Persistent;
    }
    (void) Capabilities;
    return Persistent;
}

bool VulkanSwapchain::isSurfaceExtentChanged() const noexcept {
    if (!Surface || !static_cast<bool>(*Handle)) {
        return false;
    }
    vk::SurfaceCapabilitiesKHR Capabilities{};
    try {
        Capabilities = Context->PhysicalDevices[Device->adapterIndex()].getSurfaceCapabilitiesKHR(*Surface->Handle);
    } catch (...) {
        return false;
    }
    constexpr uint32_t UndefinedExtent = std::numeric_limits<uint32_t>::max();
    if (Capabilities.currentExtent.width == UndefinedExtent || Capabilities.currentExtent.height == UndefinedExtent) {
        return false;
    }
    if (Capabilities.currentExtent.width == 0 || Capabilities.currentExtent.height == 0) {
        return false;   // 最小化: 交由 acquire 失败/空图跳过
    }
    return Capabilities.currentExtent.width != Desc.Width || Capabilities.currentExtent.height != Desc.Height;
}

AcquireResult VulkanSwapchain::acquireNextImage(const std::shared_ptr<RSemaphore> &SignalSemaphore,
                                                const std::shared_ptr<RFence> &SignalFence,
                                                uint64_t TimeoutNanoseconds) {
    if (Context->isDeviceLost()) return { EAcquireStatus::DeviceLost, 0, 0 };
    if (!Surface || Surface != Context->Surface) return { EAcquireStatus::SurfaceLost, 0, 0 };
    if (!static_cast<bool>(*Handle)) return { EAcquireStatus::NotReady, 0, 0 };
    // Windows 缩放缺陷: acquire 仍返回 Success, 主动比对尺寸提前报 OutOfDate
    if (isSurfaceExtentChanged()) {
        recordStatus(ESwapchainStatus::OutOfDate);
        return { EAcquireStatus::OutOfDate, 0, 0 };
    }
    // 跨对象校验: 二元信号量 + 同设备
    vk::Semaphore Semaphore{};
    if (SignalSemaphore) {
        auto *Sem = dynamic_cast<VulkanSemaphore *>(SignalSemaphore.get());
        if (!Sem || &Sem->getDevice() != Device || Sem->isTimeline()) {
            throw std::invalid_argument("acquireNextImage: 需要本设备的二元信号量");
        }
        Semaphore = Sem->vkSemaphore();
    }
    vk::Fence Fence{};
    if (SignalFence) {
        auto *Fnc = dynamic_cast<VulkanFence *>(SignalFence.get());
        if (!Fnc || &Fnc->getDevice() != Device) {
            throw std::invalid_argument("acquireNextImage: fence 属于其他设备或后端");
        }
        Fence = Fnc->vkFence();
    }
    if (!SignalSemaphore && !SignalFence) {
        throw std::invalid_argument("acquireNextImage: 需要信号量或 fence 作为完成信号");
    }
    try {
        const auto Result = Handle.acquireNextImage(TimeoutNanoseconds, Semaphore, Fence);
        const auto Status = vulkan_wsi::mapAcquire(Result.result);
        if (!Status) {
            throw std::runtime_error("acquireNextImage: 未知获取结果");
        }
        recordStatus(vulkan_wsi::mapStatus(Result.result).value_or(ESwapchainStatus::Ready));
        AcquireResult Out{};
        Out.Status = *Status;
        Out.ImageIndex = Result.value;
        Out.Generation = (*Status == EAcquireStatus::Success || *Status == EAcquireStatus::Suboptimal)
                             ? Generation : 0;
        return Out;
    } catch (const vk::SystemError &Error) {
        const auto Result = vulkan_wsi::resultFromSystemError(Error);
        if (const auto Status = vulkan_wsi::mapAcquire(Result)) {
            if (const auto Health = vulkan_wsi::mapStatus(Result)) {
                recordStatus(*Health);
            }
            return { *Status, 0, 0 };
        }
        throw;
    }
}

bool VulkanSwapchain::retirePresentGeneration() noexcept {
    if (!static_cast<bool>(*Handle) || Context->isDeviceLost()) {
        return !Context->isDeviceLost();
    }
    try {
        // 窄同步: 仅呈现队列空闲即可证明 WSI 二元等待被消费
        Context->Device.getQueue(Context->PresentQueueFamilyIndex, 0).waitIdle();
        return true;
    } catch (const vk::SystemError &Error) {
        if (vulkan_wsi::resultFromSystemError(Error) == vk::Result::eErrorDeviceLost) {
            Context->markDeviceLost();
        }
        return false;
    }
}

void VulkanSwapchain::releaseImages() {
    // 视图必须先于交换链销毁(视图引用其图像)
    Views.clear();
    Images.clear();
}

void VulkanSwapchain::create(vk::SwapchainKHR OldSwapchain) {
    auto &PD = Context->PhysicalDevices[Device->adapterIndex()];
    const auto Caps = PD.getSurfaceCapabilitiesKHR(*Surface->Handle);

    // 1. 格式: 首选精确匹配; RequireExact 时失败即抛错
    const auto Formats = PD.getSurfaceFormatsKHR(*Surface->Handle);
    if (Formats.empty()) {
        throw std::runtime_error("createSwapchain: 表面没有可用格式");
    }
    vk::SurfaceFormatKHR Chosen{};
    bool Found = false;
    const vk::Format PreferredVk = toVkFormat(Desc.PreferredFormat);
    const vk::ColorSpaceKHR PreferredCS = toVkColorSpace(Desc.ColorSpace);
    for (const auto &F : Formats) {
        if (F.format == PreferredVk && F.colorSpace == PreferredCS) {
            Chosen = F;
            Found = true;
            break;
        }
    }
    if (!Found && Desc.RequireExactFormatAndColorSpace) {
        throw std::runtime_error("createSwapchain: 首选格式/色彩空间不可用(RequireExact)");
    }
    if (!Found) {
        for (const auto &F : Formats) {
            if (F.format == vk::Format::eB8G8R8A8Unorm && F.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear) {
                Chosen = F;
                Found = true;
                break;
            }
        }
    }
    if (!Found) {
        for (const auto &F : Formats) {
            if (F.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear) {
                Chosen = F;
                Found = true;
                break;
            }
        }
    }
    if (!Found) {
        Chosen = Formats.front();
    }
    Format = fromVkFormat(Chosen.format);
    ColorSpace = fromVkColorSpace(Chosen.colorSpace);

    // 2. 呈现模式: 首选命中即用, 否则 Mailbox→FifoRelaxed→Immediate→Fifo
    const auto Modes = PD.getSurfacePresentModesKHR(*Surface->Handle);
    auto Supported = [&](EPresentMode Mode) {
        return std::find(Modes.begin(), Modes.end(), toVkPresentMode(Mode)) != Modes.end();
    };
    const EPresentMode Order[] = { Desc.PreferredPresentMode, EPresentMode::Mailbox,
                                   EPresentMode::FifoRelaxed, EPresentMode::Immediate, EPresentMode::Fifo };
    PresentMode = vk::PresentModeKHR::eFifo;
    for (const EPresentMode Mode : Order) {
        if (Supported(Mode)) {
            PresentMode = toVkPresentMode(Mode);
            break;
        }
    }

    // 3. 图像数
    uint32_t ImageCount = std::max(Desc.MinImageCount, Caps.minImageCount);
    if (Caps.maxImageCount != 0) {
        ImageCount = std::min(ImageCount, Caps.maxImageCount);
    }

    // 4. 尺寸
    uint32_t W = Desc.Width, H = Desc.Height;
    if (Caps.currentExtent.width != UINT32_MAX) {
        W = Caps.currentExtent.width;
        H = Caps.currentExtent.height;
    } else {
        W = std::clamp(W, Caps.minImageExtent.width, Caps.maxImageExtent.width);
        H = std::clamp(H, Caps.minImageExtent.height, Caps.maxImageExtent.height);
    }
    if (W == 0 || H == 0) {
        throw std::runtime_error("createSwapchain: 表面尺寸为 0");
    }

    const vk::ImageUsageFlags Usage = toVkImageUsage(Desc.ImageUsage) | vk::ImageUsageFlagBits::eColorAttachment;
    if (!(Caps.supportedUsageFlags & vk::ImageUsageFlagBits::eColorAttachment)) {
        throw std::runtime_error("createSwapchain: 表面不支持 COLOR_ATTACHMENT");
    }

    // 5. 合成/变换/共享
    vk::CompositeAlphaFlagBitsKHR Alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    if (!(Caps.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque)) {
        if (Caps.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eInherit) {
            Alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
        } else if (Caps.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::ePreMultiplied) {
            Alpha = vk::CompositeAlphaFlagBitsKHR::ePreMultiplied;
        } else if (Caps.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::ePostMultiplied) {
            Alpha = vk::CompositeAlphaFlagBitsKHR::ePostMultiplied;
        } else {
            throw std::runtime_error("createSwapchain: 表面不支持任何合成模式");
        }
    }
    vk::SharingMode Sharing = vk::SharingMode::eExclusive;
    std::vector<uint32_t> Families;
    if (Device->graphicsFamily() != Device->presentFamily()) {
        Sharing = vk::SharingMode::eConcurrent;
        Families = Device->queueFamilies();
    }

    vk::SwapchainCreateInfoKHR Info({}, *Surface->Handle, ImageCount, Chosen.format, Chosen.colorSpace,
                                    vk::Extent2D{ W, H }, 1, Usage, Sharing, Families,
                                    Caps.currentTransform, Alpha, PresentMode, Desc.Clipped, OldSwapchain);
    Handle = Context->Device.createSwapchainKHR(Info);
    NativeHandle = toVoidHandle(static_cast<VkSwapchainKHR>(*Handle));

    // 6. 包装后备缓冲(外部图像, 生命周期归交换链)
    ImageDescriptor ImageDesc{};
    ImageDesc.Format = Format;
    ImageDesc.Dimension = EImageDimension::Texture2D;
    ImageDesc.Width = W;
    ImageDesc.Height = H;
    ImageDesc.MipLevels = 1;
    ImageDesc.ArrayLayers = 1;
    ImageDesc.Samples = ESampleCount::Count1;
    ImageDesc.Usage = Desc.ImageUsage;
    ImageDesc.Tiling = EImageTiling::Optimal;
    for (const VkImage Raw : Handle.getImages()) {
        auto Image = VulkanImage::wrapExternal(Device, ImageDesc, Raw);
        ImageViewDescriptor ViewDesc{};
        ViewDesc.Image = Image;
        ViewDesc.Format = Format;
        ViewDesc.Dimension = EImageDimension::Texture2D;
        ViewDesc.Aspect = EImageAspect::Color;
        Images.push_back(Image);
        Views.push_back(Device->createImageView(ViewDesc));
    }
    ++Generation;
    Status.store(ESwapchainStatus::Ready, std::memory_order_relaxed);
    // 评审修复: 记录实际选中尺寸(surface caps 可能钳制请求尺寸; 全屏切换/
    // DPI 变化时二者不同)。getDescriptor() 从此反映交换链真实 extent,
    // RhiSystem 据此更新窗口尺寸与渲染目标。
    Desc.Width = W;
    Desc.Height = H;
}

void VulkanSwapchain::recreate(uint32_t Width, uint32_t Height) {
    Desc.Width = Width;
    Desc.Height = Height;
    if (Width == 0 || Height == 0) {
        // 最小化: 退休呈现 + 释放图像 + OutOfDate(优雅降级)
        if (!retirePresentGeneration()) return;
        releaseImages();
        Handle = nullptr;
        Status.store(ESwapchainStatus::OutOfDate, std::memory_order_relaxed);
        return;
    }
    if (Context->isDeviceLost()) {
        throw std::runtime_error("VulkanSwapchain::recreate: 设备已丢失");
    }
    if (!Surface || Surface != Context->Surface) {
        throw std::runtime_error("VulkanSwapchain::recreate: surface 已换代, 请先 recoverSurface");
    }
    if (!retirePresentGeneration()) {
        throw std::runtime_error("VulkanSwapchain::recreate: 呈现退休失败(设备丢失)");
    }
    releaseImages();
    // 旧交换链句柄在 create 内部新 Handle 赋值时才销毁(vk::raii), 保证
    // oldSwapchain 参数指向的仍是合法句柄
    create(*Handle);
}

bool VulkanSwapchain::recoverSurface(uint32_t Width, uint32_t Height) {
    if (Context->isDeviceLost() || !Context->Surface) {
        return false;
    }
    if (!retirePresentGeneration()) {
        return false;
    }
    releaseImages();
    Handle = nullptr;
    Surface = Context->Surface;   // 采纳新代际 surface
    Desc.Width = Width;
    Desc.Height = Height;
    if (Width == 0 || Height == 0) {
        Status.store(ESwapchainStatus::OutOfDate, std::memory_order_relaxed);
        return true;
    }
    try {
        create(nullptr);
        return true;
    } catch (const vk::SystemError &Error) {
        if (const auto Mapped = vulkan_wsi::mapStatus(vulkan_wsi::resultFromSystemError(Error))) {
            recordStatus(*Mapped);
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool VulkanSwapchain::setHDRMetadata(const HDRMetadata &Metadata) {
    if (!Context->EnabledCapabilities.HdrMetadata) {
        return false;
    }
    const auto Fn = Context->Device.getProcAddr("vkSetHdrMetadataEXT");
    if (!Fn) {
        return false;
    }
    auto SetFn = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(Fn);
    VkHdrMetadataEXT Raw{};
    Raw.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
    Raw.displayPrimaryRed = { Metadata.DisplayPrimaries[0][0], Metadata.DisplayPrimaries[0][1] };
    Raw.displayPrimaryGreen = { Metadata.DisplayPrimaries[1][0], Metadata.DisplayPrimaries[1][1] };
    Raw.displayPrimaryBlue = { Metadata.DisplayPrimaries[2][0], Metadata.DisplayPrimaries[2][1] };
    Raw.whitePoint = { Metadata.WhitePoint[0], Metadata.WhitePoint[1] };
    Raw.maxLuminance = Metadata.MaxLuminance;
    Raw.minLuminance = Metadata.MinLuminance;
    Raw.maxContentLightLevel = Metadata.MaxContentLightLevel;
    Raw.maxFrameAverageLightLevel = Metadata.MaxFrameAverageLightLevel;
    VkSwapchainKHR RawSwapchain = static_cast<VkSwapchainKHR>(*Handle);
    SetFn(static_cast<VkDevice>(*Context->Device), 1, &RawSwapchain, &Raw);
    return true;
}

} // namespace pictor::rhi
