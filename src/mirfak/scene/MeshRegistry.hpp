#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// MeshRegistry.hpp — GPU 网格注册表(资产上传)
// ============================================================================
//
// 持久层资源: registerMesh 把 CPU 网格数据上传为设备缓冲并登记; 返回的
// MeshHandle 由 Scene 的 MeshComponent 引用。B2 起网格共用一对 append-only
// 顶点/索引池(共享 VB/IB), GpuMesh 只记录池内偏移与数量 —— GPU 剔除
// indirect 路径只需绑定池一次, DrawIndexedIndirect 的 firstIndex/vertexOffset
// 由 per-mesh 常量 SSBO(cull compute 读)与 args 缓冲携带。
//
// per-mesh 常量 SSBO(Storage, CPUToGPU 持久映射, GPU 侧只读): 按句柄槽位
// 索引, 元素 uint4{indexCount, firstIndex, vertexOffset, indexed}, 注册时
// 写入、注销时清零(与 SceneShaderLayout.hpp::SceneMeshConstants 一致)。
//
// unregister/clear 以设备侧引用计数交还(deferRelease 语义由调用方帧槽位
// 退休保证; 本类不等待 GPU —— 关闭路径由 RenderService 先排空帧)。
// 池扩容(容量倍增)会整体复制旧内容: 已登记偏移在新缓冲中保持有效; 旧池
// 缓冲由在途命令列表的 retain 保活(与 debug VB 槽位同一约定)。
//
// 线程契约: registerMesh/unregisterMesh 仅允许在渲染线程未录制时调用
// (主线程/装配线程在帧间或启动期调用) —— 共享池与 per-mesh 常量 SSBO 的
// 持久映射指针为 CPU 直写, 不得与在途命令列表的 GPU 读取并发; 渲染线程
// 运行期间只读(sharedVertexBuffer 等访问器)。本类自身无锁。

#include <infra/math/Geometry.hpp>
#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <vector>

#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>
#include <mirfak/scene/Primitives.hpp>
#include <mirfak/scene/Scene.hpp>

namespace pictor::mirfak::scene {

/** @brief GPU 侧网格(共享池内区间 + 本地包围盒)。 */
struct GpuMesh
{
    uint32_t VertexCount{0};
    uint32_t IndexCount{0};
    uint32_t VertexOffset{0};   // 共享顶点池内偏移(顶点数)
    uint32_t IndexOffset{0};    // 共享索引池内偏移(索引数)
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

    /** @brief 共享顶点池(全部网格共用; B2 间接绘制单次绑定)。 */
    [[nodiscard]] std::shared_ptr<rhi::RBuffer> const& sharedVertexBuffer() const noexcept;
    /** @brief 共享索引池(索引网格共用)。 */
    [[nodiscard]] std::shared_ptr<rhi::RBuffer> const& sharedIndexBuffer() const noexcept;

    /** @brief per-mesh 常量 SSBO(GPU 只读; cull compute set1/binding1)。 */
    [[nodiscard]] std::shared_ptr<rhi::RBuffer> const& meshConstantsBuffer() const noexcept;

    /** @brief 设备失效: 清空全部 GPU 网格与共享池(CPU 源数据由调用方保留)。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Pool
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        uint64_t Capacity{0};
        uint64_t Cursor{0};
    };

    bool ensurePoolCapacity(Pool& In, uint64_t RequiredBytes, rhi::EBufferUsage_t Usage,
                            char const* DebugName) noexcept;
    bool ensureMeshConstantsCapacity(uint64_t RequiredBytes) noexcept;

    infra::HandlePool<MeshTag, GpuMesh> Meshes;
    rhi::RDevice* Device{nullptr};

    Pool VertexPool;                       // 共享顶点池(Vertex)
    Pool IndexPool;                        // 共享索引池(Index)
    std::shared_ptr<rhi::RBuffer> MeshConstants;      // per-mesh 常量 SSBO(Storage)
    uint8_t* MeshConstantsMapped{nullptr};
    uint64_t MeshConstantsCapacity{0};
};

} // namespace pictor::mirfak::scene
