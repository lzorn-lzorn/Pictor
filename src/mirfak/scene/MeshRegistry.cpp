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
//     并返回无效句柄; 已创建的缓冲随局部 shared_ptr 释放;
//   * 评审修复(L4): 顶点/索引/常量三处容量预检前置, 全部就绪后才开始
//     任何写入 —— 部分失败不留孤儿写入(此前顶点池 append 成功、索引池
//     失败即返回, 已推进的 Cursor 成为无句柄可交还的泄漏区间);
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
#include <limits>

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

    // 评审修复(L11): 顶点/索引计数与池内偏移均以 uint32 记录(GpuMesh 布局
    // 与 per-mesh 常量契约), 写入前校验超限 —— 截断会给出错误偏移/计数,
    // indirect 绘制将读到其他网格的数据。
    constexpr uint64_t U32Max = std::numeric_limits<uint32_t>::max();
    if (static_cast<uint64_t>(Mesh.Vertices.size()) > U32Max
        || static_cast<uint64_t>(Mesh.Indices.size()) > U32Max) {
        std::fprintf(stderr, "[MeshRegistry] registerMesh: 顶点/索引数超 uint32 上限, 拒绝上传\n");
        return {};
    }

    try {
        GpuMesh Gpu;
        Gpu.VertexCount = static_cast<uint32_t>(Mesh.Vertices.size());
        Gpu.IndexCount = static_cast<uint32_t>(Mesh.Indices.size());
        Gpu.Indexed = !Mesh.Indices.empty();
        Gpu.Bounds = Mesh.Bounds;

        uint64_t const VbBytes =
            static_cast<uint64_t>(Mesh.Vertices.size()) * sizeof(VertexPositionNormalColor);
        uint64_t const IbBytes = Gpu.Indexed
            ? static_cast<uint64_t>(Mesh.Indices.size()) * sizeof(uint32_t) : 0;

        // 评审修复(L4): 全部容量预检前置。顶点池/索引池扩容可提前发生
        // (容量倍增只复制旧内容, 无数据语义); 但数据写入(拷贝 + Cursor
        // 推进)必须全部压到"三处容量均已就绪"之后 —— 否则顶点池 append
        // 成功、索引池扩容失败即返回, 已推进的 Cursor 成为无句柄可交还
        // 的孤儿区间(共享池空间泄漏)。预检后写入无失败路径, 失败面为 0。
        if (!ensurePoolCapacity(VertexPool, VertexPool.Cursor + VbBytes,
                                rhi::EBufferUsage_t::Vertex, "SceneMeshSharedVertexPool")) {
            return {};
        }
        if (Gpu.Indexed
            && !ensurePoolCapacity(IndexPool, IndexPool.Cursor + IbBytes,
                                   rhi::EBufferUsage_t::Index, "SceneMeshSharedIndexPool")) {
            return {};
        }
        uint64_t const VertexOffsetCount = VertexPool.Cursor / sizeof(VertexPositionNormalColor);
        uint64_t const IndexOffsetCount = Gpu.Indexed ? IndexPool.Cursor / sizeof(uint32_t) : 0;
        if (VertexOffsetCount > U32Max || IndexOffsetCount > U32Max) {
            std::fprintf(stderr, "[MeshRegistry] registerMesh: 池内偏移超 uint32 上限, 拒绝上传\n");
            return {};
        }
        Gpu.VertexOffset = static_cast<uint32_t>(VertexOffsetCount);
        Gpu.IndexOffset = static_cast<uint32_t>(IndexOffsetCount);

        MeshHandle const Handle = Meshes.create(Gpu);
        if (!Handle.isValid()) {
            // 防御性保留(L10): HandlePool::create 当前无失败路径(空闲槽/追加
            // 必成功), 此分支仅为未来实现变更预留 —— 不校验而直接使用无效
            // 句柄会以越界 Index 写常量缓冲。
            std::fprintf(stderr, "[MeshRegistry] registerMesh: 句柄池分配失败\n");
            return {};
        }

        // per-mesh 常量槽容量(槽位 = 句柄 Index)。失败仅销毁句柄: 至此尚未
        // 有任何池写入, 无孤儿数据。
        uint64_t const RequiredBytes = (static_cast<uint64_t>(Handle.Index) + 1) * MeshConstantsStride;
        if (!ensureMeshConstantsCapacity(RequiredBytes)) {
            std::fprintf(stderr, "[MeshRegistry] registerMesh: per-mesh 常量写入失败(网格 %u)\n",
                         Handle.Index);
            Meshes.destroy(Handle);
            return {};
        }

        // ---- 容量全部就绪: 一次性完成全部写入(此后无失败路径) ----
        std::memcpy(VertexPool.Mapped + VertexPool.Cursor, Mesh.Vertices.data(),
                    static_cast<size_t>(VbBytes));
        VertexPool.Cursor += VbBytes;
        if (Gpu.Indexed) {
            std::memcpy(IndexPool.Mapped + IndexPool.Cursor, Mesh.Indices.data(),
                        static_cast<size_t>(IbBytes));
            IndexPool.Cursor += IbBytes;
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
    // 评审修复(H4): 先校验句柄世代存活再清零常量槽。HandlePool::destroy 对
    // 陈旧句柄是 no-op, 但 memset 没有世代校验 —— 陈旧句柄的 Index 可能已
    // 被新注册的网格复用, 直接清零会抹掉新网格的 per-mesh 常量
    // (indexed=0 → GPU 剔除按"未注册"跳过该网格, 间接绘制静默丢失)。
    // get() 通过(isAlive: 在界 && 有值 && 世代匹配)后, 本槽位常量必属于
    // 该句柄注册时的网格, 清零安全。
    if (Meshes.get(MeshHandleValue) != nullptr && MeshConstantsMapped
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
