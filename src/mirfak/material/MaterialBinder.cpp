// ============================================================================
// MaterialBinder.cpp — 材质运行时绑定: 实例私有 UBO 打包 + RBindGroup
// ============================================================================
//
// bind() 保证实例 uniform 段与绑定组就绪:
//   * 世代不符(BindGeneration != Generation, 设备失效)或缺 GPU 缓存
//     → 重建 UBO + 绑定组;
//   * 同世代仅 Dirty → 重写 UBO 内容(map/memcpy/unmap), 复用绑定组。
// UBO 为 CPUToGPU 持久映射缓冲, 按模板 ParamOffset/打包规则逐参数写入;
// Mat4 参数在 v1 无值槽语义(Values 每参数仅 array<float,4>), 写入 0。
// 设备失效: invalidateDeviceResources() 清布局缓存并递增世代;
// 实例 GPU 字段由后续 bind() 按世代惰性重建(CPU 值保留)。

#include <mirfak/material/MaterialBinder.hpp>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pictor::mirfak::material {

namespace {

// 与 Material.cpp 约定的哨兵: 模板创建时被跳过的参数槽位。
constexpr uint32_t ParamOffsetInvalid = ~0u;

// 按模板布局把实例参数值打包进 UBO 字节区(整块先清零, 保证对齐空洞为 0)。
void WriteUniforms(MaterialTemplate const& Tmpl, MaterialInstance const& Inst,
                   std::byte* Destination) noexcept
{
    std::memset(Destination, 0, Tmpl.UniformSize);
    size_t const Count = Tmpl.Desc.Params.size() < Tmpl.ParamOffset.size()
                             ? Tmpl.Desc.Params.size()
                             : Tmpl.ParamOffset.size();
    for (size_t I = 0; I < Count; ++I) {
        uint32_t const Offset = Tmpl.ParamOffset[I];
        if (Offset == ParamOffsetInvalid) {
            continue;                    // 模板创建时被跳过的参数
        }
        uint32_t const Size = packedSizeOf(Tmpl.Desc.Params[I].Type);
        if (Size == 0) {
            continue;
        }
        if (Tmpl.Desc.Params[I].Type == shaders::EParamType::Mat4) {
            // v1: Mat4 默认值未提供(值槽仅 array<float,4>, 且无 setMat4 接口),
            // 该 64 字节槽保持清零(上方 memset 已处理)。
            continue;
        }
        // Values 每参数为 array<float,4>: 标量写前 4 字节(x), Vec3 写前 12 字节(xyz),
        // 整型参数按位拷贝 float 槽(v1 简化, 与值槽设计一致)。
        std::memcpy(Destination + Offset, Inst.Values[I].data(), Size);
    }
}

// 把打包字节写回 UBO: map → 写 → unmap → flush(非一致内存安全)。
bool UploadUniforms(rhi::RBuffer& Buffer, MaterialTemplate const& Tmpl,
                    MaterialInstance const& Inst) noexcept
{
    void* Mapped = Buffer.map(0, Tmpl.UniformSize);
    if (!Mapped) {
        return false;                    // 仅 CPU 可访问缓冲保证可用; 失败交由调用方处理
    }
    WriteUniforms(Tmpl, Inst, static_cast<std::byte*>(Mapped));
    Buffer.unmap();
    Buffer.flush(0, Tmpl.UniformSize);
    return true;
}

} // namespace

struct MaterialBinder::Impl
{
    // 布局缓存: 模板句柄 → 设备绑定布局(设备失效时整体清空)。
    std::unordered_map<MaterialTemplateHandle, std::shared_ptr<rhi::RBindGroupLayout>,
                       infra::HandleHasher<MaterialTemplateTag>>
        Layouts;
    // 世代计数器: 设备失效时递增; 实例 BindGeneration 与它不符 → 重建 GPU 缓存。
    uint64_t Generation{1};
};

// 嵌套类型 MaterialBinder::Impl 与同名数据成员(unique_ptr)发生名称隐藏:
// 类作用域内限定查找 Impl 一律命中成员, 因此这里用 elaborated-type-specifier
// (new struct MaterialBinder::Impl)绕过遮蔽, 且本处(成员初始化器)具备私有访问权。
MaterialBinder::MaterialBinder(rhi::RDevice& Device)
    : Impl(new struct MaterialBinder::Impl), Device(&Device)
{
}

MaterialBinder::~MaterialBinder() = default;

std::shared_ptr<rhi::RBindGroupLayout> MaterialBinder::layout(MaterialLibrary& Library,
                                                               MaterialTemplateHandle T)
{
    MaterialTemplate const* Tmpl = Library.get(T);
    if (!Tmpl || !Tmpl->Manifest) {
        return nullptr;                  // 模板/清单失效
    }
    auto const It = Impl->Layouts.find(T);
    if (It != Impl->Layouts.end()) {
        return It->second;
    }

    // 按清单 LayoutEntries(set0 = 实例 UBO)建布局并缓存。
    rhi::BindGroupLayoutDescriptor Desc;
    Desc.Entries  = Tmpl->Manifest->LayoutEntries;
    Desc.DebugName = Tmpl->Desc.Name + "_ubo_layout";

    std::shared_ptr<rhi::RBindGroupLayout> NewLayout = Device->createBindGroupLayout(Desc);
    if (!NewLayout) {
        return nullptr;
    }
    Impl->Layouts.emplace(T, NewLayout);
    return NewLayout;
}

std::shared_ptr<rhi::RBindGroup> MaterialBinder::bind(MaterialLibrary& Library,
                                                       MaterialInstanceHandle H)
{
    MaterialInstance* Inst = Library.get(H);
    if (!Inst) {
        return nullptr;
    }
    MaterialTemplate* Tmpl = Library.get(Inst->Template);
    if (!Tmpl || !Tmpl->Manifest) {
        return nullptr;                  // 模板/清单失效
    }
    if (Tmpl->UniformSize == 0) {
        std::fprintf(stderr, "[MaterialBinder] 模板 '%s' 无可用 uniform 参数, 无法绑定\n",
                     Tmpl->Desc.Name.c_str());
        return nullptr;
    }

    // 世代不符(设备失效)或 GPU 缓存缺失 → 全量重建 UBO + 绑定组。
    bool const Stale = (Inst->BindGeneration != Impl->Generation)
                       || !Inst->UniformBuffer || !Inst->BindGroup;
    if (Stale) {
        rhi::BufferDescriptor BufferDesc;
        BufferDesc.Size              = Tmpl->UniformSize;
        BufferDesc.Usage             = rhi::EBufferUsage(rhi::EBufferUsage_t::Uniform);
        BufferDesc.MemoryUsage       = rhi::EMemoryUsage::CPUToGPU;
        BufferDesc.PersistentlyMapped = true;
        BufferDesc.DebugName         = Tmpl->Desc.Name + "_ubo";

        Inst->UniformBuffer = Device->createBuffer(BufferDesc);
        if (!Inst->UniformBuffer) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s' UBO 创建失败\n",
                         Tmpl->Desc.Name.c_str());
            return nullptr;
        }
        if (!UploadUniforms(*Inst->UniformBuffer, *Tmpl, *Inst)) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s' UBO map 失败\n",
                         Tmpl->Desc.Name.c_str());
            return nullptr;
        }

        std::shared_ptr<rhi::RBindGroupLayout> GroupLayout = layout(Library, Inst->Template);
        if (!GroupLayout) {
            return nullptr;
        }

        rhi::BindGroupDescriptor GroupDesc;
        GroupDesc.Layout = GroupLayout;
        // set0/binding0: 实例私有 UBO 整段。
        GroupDesc.Entries.push_back(
            { 0, 0, rhi::BufferBinding{ Inst->UniformBuffer, 0, Tmpl->UniformSize } });
        GroupDesc.DebugName = Tmpl->Desc.Name + "_material";

        Inst->BindGroup = Device->createBindGroup(GroupDesc);
        if (!Inst->BindGroup) {
            return nullptr;              // BindGeneration 未更新 → 下次 bind 重试
        }
        Inst->BindGeneration = Impl->Generation;
    } else if (Inst->Dirty) {
        // 世代一致且参数脏: 仅重写 UBO 内容, 绑定组复用。
        if (!UploadUniforms(*Inst->UniformBuffer, *Tmpl, *Inst)) {
            return nullptr;              // Dirty 保留 → 下次 bind 重试
        }
    }

    Inst->Dirty = false;
    return Inst->BindGroup;
}

void MaterialBinder::invalidateDeviceResources() noexcept
{
    // 清空布局缓存并推进世代; 实例的 UBO/绑定组由后续 bind() 按世代惰性重建,
    // CPU 侧参数值(Dirty/Version/Values)保留。
    Impl->Layouts.clear();
    ++Impl->Generation;
}

} // namespace pictor::mirfak::material
