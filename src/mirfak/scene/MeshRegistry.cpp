// ============================================================================
// MeshRegistry.cpp — GPU 网格注册表(资产上传)
// ============================================================================
//
// registerMesh 把 CPU 网格数据上传为共享顶点/索引池内的一个区间并登记:
//   * CPUToGPU + PersistentlyMapped 缓冲, map/memcpy 直接写入, 调用返回时
//     数据已可用(与 Game 三角形路径一致);
//   * 池容量不足时倍增扩容并整体复制旧内容 —— 已登记偏移在新池中保持有效;
//   * per-mesh 常量 SSBO 按句柄槽位写 uint4{indexCount, firstIndex,
//     vertexOffset, indexed}(GPU 只读, 供 cull compute);
//   * 任何一步失败(设备空指针/缓冲创建失败/map 失败/异常)均打印 stderr
//     并返回无效句柄; 已创建的缓冲随局部 shared_ptr 释放。
//   * unregister/clear 以设备侧引用计数的释放语义交还资源(本类不等待
//     GPU —— 关闭路径由 RenderService 先排空帧)。
//
// 共享池契约(B2): 几何/阴影 pass 绑定池一次即可覆盖全部网格; 间接绘制的
// firstIndex/vertexOffset 由 per-mesh 常量与 cull 产出的 args 携带。

#include <mirfak/scene/MeshRegistry.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>

namespace pictor::mirfak::scene {

namespace {

// per-mesh 常量 SSBO 元素(与 render::SceneShaderLayout.hpp::SceneMeshConstants
// 契约一致: uint4{indexCount, firstIndex, vertexOffset, indexed}; 此处不引用
// render 头以保持 scene → render 无依赖)。
constexpr uint64_t MeshConstantsStride = 16;

} // namespace

MeshRegistry::MeshRegistry(rhi::RDevice& InDevice)
    : Device(&InDevice)
{
}

MeshRegistry::~MeshRegistry()
{
    Meshes.clear();
}

bool MeshRegistry::ensurePoolCapacity(Pool& In, uint64_t RequiredBytes,
                                      rhi::EBufferUsage_t Usage,
                                      char const* DebugName) noexcept
{
    if (In.Buffer && In.Capacity >= RequiredBytes && In.Mapped) {
        return true;
    }
    uint64_t const NewCapacity = std::max<uint64_t>(In.Capacity * 2, RequiredBytes);
    rhi::BufferDescriptor Desc;
    Desc.Size = NewCapacity;
    Desc.Usage = Usage;
    Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
    Desc.PersistentlyMapped = true;
    Desc.DebugName = DebugName;
    std::shared_ptr<rhi::RBuffer> NewBuffer = Device->createBuffer(Desc);
    if (!NewBuffer || !NewBuffer->isValid()) {
        std::fprintf(stderr, "[MeshRegistry] %s 创建失败\n", DebugName);
        return false;
    }
    uint8_t* NewMapped = static_cast<uint8_t*>(NewBuffer->map(0, NewCapacity));
    if (NewMapped == nullptr) {
        std::fprintf(stderr, "[MeshRegistry] %s map 失败\n", DebugName);
        return false;
    }
    // 扩容整体复制旧内容: 已登记的池内偏移在新缓冲中保持有效。
    if (In.Mapped && In.Cursor > 0) {
        std::memcpy(NewMapped, In.Mapped, static_cast<size_t>(In.Cursor));
    }
    // 旧池缓冲交还(在途命令列表经 retain 保活 —— 与 debug VB 槽位同一约定)。
    In.Buffer = std::move(NewBuffer);
    In.Mapped = NewMapped;
    In.Capacity = NewCapacity;
    return true;
}

bool MeshRegistry::ensureMeshConstantsCapacity(uint64_t RequiredBytes) noexcept
{
    if (MeshConstants && MeshConstantsCapacity >= RequiredBytes && MeshConstantsMapped) {
        return true;
    }
    uint64_t const NewCapacity = std::max<uint64_t>(MeshConstantsCapacity * 2, RequiredBytes);
    rhi::BufferDescriptor Desc;
    Desc.Size = NewCapacity;
    Desc.Usage = rhi::EBufferUsage_t::Storage;   // GPU 只读(cull compute)
    Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
    Desc.PersistentlyMapped = true;
    Desc.DebugName = "SceneMeshConstants";
    std::shared_ptr<rhi::RBuffer> NewBuffer = Device->createBuffer(Desc);
    if (!NewBuffer || !NewBuffer->isValid()) {
        std::fprintf(stderr, "[MeshRegistry] per-mesh 常量 SSBO 创建失败\n");
        return false;
    }
    uint8_t* NewMapped = static_cast<uint8_t*>(NewBuffer->map(0, NewCapacity));
    if (NewMapped == nullptr) {
        std::fprintf(stderr, "[MeshRegistry] per-mesh 常量 SSBO map 失败\n");
        return false;
    }
    // 评审修复: 扩容区必须清零 —— cull compute 按句柄槽位索引读 uint4
    // (indexCount/firstIndex/vertexOffset/indexed), 未注册槽位的陈旧字节会
    // 被当作合法网格参数(indirect 乱画)。此前依赖"注册必写/注销必清"约定,
    // 无全局不变量保障; 新缓冲整段清零, 拷贝旧内容后扩容区保持零值。
    std::memset(NewMapped, 0, static_cast<size_t>(NewCapacity));
    if (MeshConstantsMapped && MeshConstantsCapacity > 0) {
        std::memcpy(NewMapped, MeshConstantsMapped, static_cast<size_t>(MeshConstantsCapacity));
    }
    MeshConstants = std::move(NewBuffer);
    MeshConstantsMapped = NewMapped;
    MeshConstantsCapacity = NewCapacity;
    return true;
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

        // 共享顶点池 append。
        uint64_t const VbBytes = static_cast<uint64_t>(Mesh.Vertices.size()) * sizeof(VertexPositionNormalColor);
        if (!ensurePoolCapacity(VertexPool, VertexPool.Cursor + VbBytes,
                                rhi::EBufferUsage_t::Vertex, "SceneMeshSharedVertexPool")) {
            return {};
        }
        Gpu.VertexOffset = static_cast<uint32_t>(VertexPool.Cursor / sizeof(VertexPositionNormalColor));
        std::memcpy(VertexPool.Mapped + VertexPool.Cursor, Mesh.Vertices.data(),
                    static_cast<size_t>(VbBytes));
        VertexPool.Cursor += VbBytes;

        // 共享索引池 append(仅索引网格)。
        if (Gpu.Indexed) {
            uint64_t const IbBytes = static_cast<uint64_t>(Mesh.Indices.size()) * sizeof(uint32_t);
            if (!ensurePoolCapacity(IndexPool, IndexPool.Cursor + IbBytes,
                                    rhi::EBufferUsage_t::Index, "SceneMeshSharedIndexPool")) {
                return {};
            }
            Gpu.IndexOffset = static_cast<uint32_t>(IndexPool.Cursor / sizeof(uint32_t));
            std::memcpy(IndexPool.Mapped + IndexPool.Cursor, Mesh.Indices.data(),
                        static_cast<size_t>(IbBytes));
            IndexPool.Cursor += IbBytes;
        }

        MeshHandle const Handle = Meshes.create(std::move(Gpu));
        if (!Handle.isValid()) {
            std::fprintf(stderr, "[MeshRegistry] registerMesh: 句柄池分配失败\n");
            return {};
        }

        // per-mesh 常量 SSBO(槽位 = 句柄 Index)。
        uint64_t const RequiredBytes = (static_cast<uint64_t>(Handle.Index) + 1) * MeshConstantsStride;
        if (!ensureMeshConstantsCapacity(RequiredBytes)) {
            std::fprintf(stderr, "[MeshRegistry] registerMesh: per-mesh 常量写入失败(网格 %u)\n",
                         Handle.Index);
            Meshes.destroy(Handle);
            return {};
        }
        uint32_t Constants[4];
        Constants[0] = Gpu.IndexCount;
        Constants[1] = Gpu.IndexOffset;
        Constants[2] = Gpu.VertexOffset;
        Constants[3] = Gpu.Indexed ? 1u : 0u;
        std::memcpy(MeshConstantsMapped + static_cast<uint64_t>(Handle.Index) * MeshConstantsStride,
                    Constants, sizeof(Constants));

        return Handle;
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
    if (MeshHandleValue.isValid() && MeshConstantsMapped
        && static_cast<uint64_t>(MeshHandleValue.Index) * MeshConstantsStride < MeshConstantsCapacity) {
        // 槽位常量清零(cull 读到的 indexed=0 → 该实例被跳过)。
        std::memset(MeshConstantsMapped + static_cast<uint64_t>(MeshHandleValue.Index) * MeshConstantsStride,
                    0, MeshConstantsStride);
    }
    Meshes.destroy(MeshHandleValue);
}

GpuMesh const* MeshRegistry::get(MeshHandle MeshHandleValue) const noexcept
{
    return Meshes.get(MeshHandleValue);
}

std::shared_ptr<rhi::RBuffer> const& MeshRegistry::sharedVertexBuffer() const noexcept
{
    return VertexPool.Buffer;
}

std::shared_ptr<rhi::RBuffer> const& MeshRegistry::sharedIndexBuffer() const noexcept
{
    return IndexPool.Buffer;
}

std::shared_ptr<rhi::RBuffer> const& MeshRegistry::meshConstantsBuffer() const noexcept
{
    return MeshConstants;
}

void MeshRegistry::invalidateDeviceResources() noexcept
{
    // 清空全部 GPU 网格与共享池(世代推进, 旧句柄全部失效; CPU 源数据由调用方保留)。
    Meshes.clear();
    VertexPool = Pool{};
    IndexPool = Pool{};
    MeshConstants.reset();
    MeshConstantsMapped = nullptr;
    MeshConstantsCapacity = 0;
}

} // namespace pictor::mirfak::scene
