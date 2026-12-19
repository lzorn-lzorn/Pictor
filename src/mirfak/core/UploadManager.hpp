#pragma once
// ============================================================================
// UploadManager.hpp — 帧槽位环状 staging 上传器
// ============================================================================
//
// 资源生命周期的"帧内"层: 每个帧槽位(与 RhiSystem 槽位对齐)持有一段
// CPUToGPU staging 缓冲, beginFrame 重置游标, stage() 在游标后切出对齐
// 区间(线性分配), flush/copy* 在录制线程把数据拷进 GPU 资源。槽位 fence
// 退休(下一轮复用同一槽位)即保证数据安全。
//
// 线程契约: stage() 与 copy* 必须同线程(录制线程), beginFrame 亦同。
// 内存不足时自动扩容(旧缓冲以 deferRelease 语义交还设备)。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pictor::mirfak {

class UploadManager
{
public:
    /** @brief 一段已写入的 staging 区间(所有权在槽位, 帧内有效)。 */
    struct UploadRegion
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint64_t Offset{0};
        uint64_t Size{0};
    };

    explicit UploadManager(uint32_t FrameSlots);
    ~UploadManager();

    UploadManager(UploadManager const&) = delete;
    UploadManager& operator=(UploadManager const&) = delete;

    /** @brief 绑定设备(构造后必须调用一次; 未绑定时 stage 安全 no-op)。 */
    void bindDevice(rhi::RDevice& Device) noexcept { BoundDevice = &Device; }

    /** @brief 帧初重置槽位游标(槽位 fence 已退休, 可安全覆写)。 */
    void beginFrame(uint32_t SlotIndex);

    /**
     * @brief 拷贝数据进 staging 并返回区间。
     * @param Data   源字节
     * @param Alignment 对齐(默认 16; 上传对齐要求 >16 的资源须显式指定)
     */
    [[nodiscard]] UploadRegion stage(std::span<std::byte const> Data, uint64_t Alignment = 16);

    /** @brief 录制 staging → GPU 缓冲拷贝(屏障由调用方负责)。 */
    void copyToBuffer(rhi::RCommandList& CommandList, UploadRegion const& Region,
                      std::shared_ptr<rhi::RBuffer> const& Dst, uint64_t DstOffset) const;

    /** @brief 录制 staging → GPU 图像拷贝(整 mip/层, 紧密行)。 */
    void copyToImage(rhi::RCommandList& CommandList, UploadRegion const& Region,
                     std::shared_ptr<rhi::RImage> const& Dst,
                     uint32_t Width, uint32_t Height,
                     uint32_t MipLevel = 0, uint32_t BaseLayer = 0) const;

    /** @brief 清空全部槽位(设备失效/关闭路径)。 */
    void clear() noexcept;

    [[nodiscard]] uint32_t frameSlots() const noexcept { return FrameSlots; }

private:
    struct Slot
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        uint64_t Capacity{0};
        uint64_t Cursor{0};
    };

    void ensureCapacity(Slot& In, uint64_t Required) noexcept;

    rhi::RDevice* BoundDevice{nullptr};   // bindDevice 登记; 单录制线程无锁
    uint32_t ActiveSlot{0};               // beginFrame 写入, stage 读取
    uint32_t FrameSlots{2};
    std::vector<Slot> Slots;
};

} // namespace pictor::mirfak
