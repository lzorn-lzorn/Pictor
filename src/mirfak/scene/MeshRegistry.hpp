#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// MeshRegistry.hpp — GPU 网格注册表(资产上传)
// ============================================================================
//
// 持久层资源: registerMesh 把 CPU 网格数据经 UploadManager 上传为设备
// 顶点/索引缓冲并登记; 返回的 MeshHandle 由 Scene 的 MeshComponent 引用。
// unregister/clear 以设备侧引用计数交还(deferRelease 语义由调用方帧槽位
// 退休保证; 本类不等待 GPU —— 关闭路径由 RenderService 先排空帧)。

#include <infra/math/Geometry.hpp>
#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <vector>

#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>
#include <mirfak/core/UploadManager.hpp>
#include <mirfak/scene/Primitives.hpp>
#include <mirfak/scene/Scene.hpp>

namespace pictor::mirfak::scene {

/** @brief GPU 侧网格。 */
struct GpuMesh
{
    std::shared_ptr<rhi::RBuffer> VertexBuffer;
    std::shared_ptr<rhi::RBuffer> IndexBuffer;
    uint32_t VertexCount{0};
    uint32_t IndexCount{0};
    bool Indexed{true};
    infra::AABB Bounds{};
};

class PICTOR_CORE_API MeshRegistry
{
public:
    explicit MeshRegistry(rhi::RDevice& Device);
    ~MeshRegistry();

    MeshRegistry(MeshRegistry const&) = delete;
    MeshRegistry& operator=(MeshRegistry const&) = delete;

    /**
     * @brief 上传网格(顶点 + 索引)并登记; 失败返回无效句柄。
     * @note CPUToGPU 持久映射缓冲 + 直接写入(与 Game 三角形路径一致);
     *       数据在调用返回时已可用。
     */
    [[nodiscard]] MeshHandle registerMesh(PrimitiveMesh const& Mesh);

    void unregisterMesh(MeshHandle MeshHandleValue) noexcept;
    [[nodiscard]] GpuMesh const* get(MeshHandle MeshHandleValue) const noexcept;

    /** @brief 设备失效: 清空全部 GPU 网格(CPU 源数据由调用方保留)。 */
    void invalidateDeviceResources() noexcept;

private:
    infra::HandlePool<MeshTag, GpuMesh> Meshes;
    rhi::RDevice* Device{nullptr};
};

} // namespace pictor::mirfak::scene
