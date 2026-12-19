// ============================================================================
// MeshRegistry.cpp — GPU 网格注册表(资产上传)
// ============================================================================
//
// registerMesh 把 CPU 网格数据上传为设备侧顶点/索引缓冲并登记:
//   * CPUToGPU + PersistentlyMapped 缓冲, map/memcpy/unmap 直接写入,
//     调用返回时数据已可用(与 Game 三角形路径一致);
//   * 任何一步失败(设备空指针/缓冲创建失败/map 失败/异常)均打印 stderr
//     并返回无效句柄; 已创建的缓冲随局部 shared_ptr 释放。
//   * unregister/clear 以设备侧引用计数的释放语义交还资源(本类不等待
//     GPU —— 关闭路径由 RenderService 先排空帧)。

#include <mirfak/scene/MeshRegistry.hpp>

#include <cstdio>
#include <cstring>
#include <exception>

namespace pictor::mirfak::scene {

MeshRegistry::MeshRegistry(rhi::RDevice& InDevice)
    : Device(&InDevice)
{
}

MeshRegistry::~MeshRegistry()
{
    Meshes.clear();
}

MeshHandle MeshRegistry::registerMesh(PrimitiveMesh const& Mesh)
{
    if (Device == nullptr) {
        std::fprintf(stderr, "[MeshRegistry] registerMesh: 设备指针为空\n");
        return {};
    }
    if (Mesh.Vertices.empty()) {
        std::fprintf(stderr, "[MeshRegistry] registerMesh: 顶点数为 0, 拒绝上传\n");
        return {};
    }

    try {
        GpuMesh Gpu;
        Gpu.VertexCount = static_cast<uint32_t>(Mesh.Vertices.size());
        Gpu.IndexCount = static_cast<uint32_t>(Mesh.Indices.size());
        Gpu.Indexed = !Mesh.Indices.empty();
        Gpu.Bounds = Mesh.Bounds;

        // 顶点缓冲: Vertex 用途, CPUToGPU + 持久映射, 直接写入。
        {
            rhi::BufferDescriptor Desc;
            Desc.Size = static_cast<rhi::DeviceSizeType>(Mesh.Vertices.size() * sizeof(VertexPositionNormalColor));
            Desc.Usage = rhi::EBufferUsage_t::Vertex;
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "SceneMeshVertexBuffer";
            Gpu.VertexBuffer = Device->createBuffer(Desc);
            if (!Gpu.VertexBuffer || !Gpu.VertexBuffer->isValid()) {
                std::fprintf(stderr, "[MeshRegistry] registerMesh: 顶点缓冲创建失败\n");
                return {};
            }
            void* Mapped = Gpu.VertexBuffer->map(0, Desc.Size);
            if (Mapped == nullptr) {
                std::fprintf(stderr, "[MeshRegistry] registerMesh: 顶点缓冲 map 失败\n");
                return {};
            }
            std::memcpy(Mapped, Mesh.Vertices.data(), Desc.Size);
            Gpu.VertexBuffer->unmap();
        }

        // 索引缓冲: 仅在 IndexCount > 0 时创建。
        if (Gpu.IndexCount > 0) {
            rhi::BufferDescriptor Desc;
            Desc.Size = static_cast<rhi::DeviceSizeType>(Mesh.Indices.size() * sizeof(uint32_t));
            Desc.Usage = rhi::EBufferUsage_t::Index;
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "SceneMeshIndexBuffer";
            Gpu.IndexBuffer = Device->createBuffer(Desc);
            if (!Gpu.IndexBuffer || !Gpu.IndexBuffer->isValid()) {
                std::fprintf(stderr, "[MeshRegistry] registerMesh: 索引缓冲创建失败\n");
                return {};
            }
            void* Mapped = Gpu.IndexBuffer->map(0, Desc.Size);
            if (Mapped == nullptr) {
                std::fprintf(stderr, "[MeshRegistry] registerMesh: 索引缓冲 map 失败\n");
                return {};
            }
            std::memcpy(Mapped, Mesh.Indices.data(), Desc.Size);
            Gpu.IndexBuffer->unmap();
        }

        return Meshes.create(std::move(Gpu));
    } catch (std::exception const& Exception) {
        std::fprintf(stderr, "[MeshRegistry] registerMesh: 异常: %s\n", Exception.what());
        return {};
    } catch (...) {
        std::fprintf(stderr, "[MeshRegistry] registerMesh: 未知异常\n");
        return {};
    }
}

void MeshRegistry::unregisterMesh(MeshHandle MeshHandleValue) noexcept
{
    Meshes.destroy(MeshHandleValue);
}

GpuMesh const* MeshRegistry::get(MeshHandle MeshHandleValue) const noexcept
{
    return Meshes.get(MeshHandleValue);
}

void MeshRegistry::invalidateDeviceResources() noexcept
{
    // 清空全部 GPU 网格(世代推进, 旧句柄全部失效; CPU 源数据由调用方保留)。
    Meshes.clear();
}

} // namespace pictor::mirfak::scene
