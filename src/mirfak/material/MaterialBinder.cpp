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
void WriteUniforms(MaterialTemplate const& Template, MaterialInstance const& Instance,
                   std::byte* Destination) noexcept
{
    std::memset(Destination, 0, Template.UniformSize);
    size_t const Count = Template.Desc.Params.size() < Template.ParamOffset.size()
                             ? Template.Desc.Params.size()
                             : Template.ParamOffset.size();
    for (size_t I = 0; I < Count; ++I) {
        uint32_t const Offset = Template.ParamOffset[I];
        if (Offset == ParamOffsetInvalid) {
            continue;                    // 模板创建时被跳过的参数
        }
        uint32_t const Size = packedSizeOf(Template.Desc.Params[I].Type);
        if (Size == 0) {
            continue;
        }
        if (Template.Desc.Params[I].Type == shaders::EParamType::Mat4) {
            // v1: Mat4 默认值未提供(值槽仅 array<float,4>, 且无 setMat4 接口),
            // 该 64 字节槽保持清零(上方 memset 已处理)。
            continue;
        }
        // Values 每参数为 array<float,4>: 标量写前 4 字节(x), Vec3 写前 12 字节(xyz),
        // 整型参数按位拷贝 float 槽(v1 简化, 与值槽设计一致)。
        std::memcpy(Destination + Offset, Instance.Values[I].data(), Size);
    }
}

// 把打包字节写回 UBO: map → 写 → unmap → flush(非一致内存安全)。
bool UploadUniforms(rhi::RBuffer& Buffer, MaterialTemplate const& Template,
                    MaterialInstance const& Instance) noexcept
{
    void* Mapped = Buffer.map(0, Template.UniformSize);
    if (!Mapped) {
        return false;                    // 仅 CPU 可访问缓冲保证可用; 失败交由调用方处理
    }
    WriteUniforms(Template, Instance, static_cast<std::byte*>(Mapped));
    Buffer.unmap();
    Buffer.flush(0, Template.UniformSize);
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
                                                               MaterialTemplateHandle TemplateHandle)
{
    MaterialTemplate const* Template = Library.get(TemplateHandle);
    if (!Template || !Template->Manifest) {
        return nullptr;                  // 模板/清单失效
    }
    auto const It = Impl->Layouts.find(TemplateHandle);
    if (It != Impl->Layouts.end()) {
        return It->second;
    }

    // 按清单 LayoutEntries(set0 = 实例 UBO)建布局并缓存。
    rhi::BindGroupLayoutDescriptor Desc;
    Desc.Entries   = Template->Manifest->LayoutEntries;
    Desc.DebugName = Template->Desc.Name + "_ubo_layout";

    std::shared_ptr<rhi::RBindGroupLayout> NewLayout = Device->createBindGroupLayout(Desc);
    if (!NewLayout) {
        return nullptr;
    }
    Impl->Layouts.emplace(TemplateHandle, NewLayout);
    return NewLayout;
}

std::shared_ptr<rhi::RBindGroup> MaterialBinder::bind(MaterialLibrary& Library,
                                                       MaterialInstanceHandle InstanceHandle)
{
    MaterialInstance* Instance = Library.get(InstanceHandle);
    if (!Instance) {
        return nullptr;
    }
    MaterialTemplate* Template = Library.get(Instance->Template);
    if (!Template || !Template->Manifest) {
        return nullptr;                  // 模板/清单失效
    }
    if (Template->UniformSize == 0) {
        std::fprintf(stderr, "[MaterialBinder] 模板 '%s' 无可用 uniform 参数, 无法绑定\n",
                     Template->Desc.Name.c_str());
        return nullptr;
    }

    // 世代不符(设备失效)或 GPU 缓存缺失 → 全量重建 UBO + 绑定组。
    bool const Stale = (Instance->BindGeneration != Impl->Generation)
                       || !Instance->UniformBuffer || !Instance->BindGroup;
    if (Stale) {
        rhi::BufferDescriptor BufferDesc;
        BufferDesc.Size              = Template->UniformSize;
        BufferDesc.Usage             = rhi::EBufferUsage(rhi::EBufferUsage_t::Uniform);
        BufferDesc.MemoryUsage       = rhi::EMemoryUsage::CPUToGPU;
        BufferDesc.PersistentlyMapped = true;
        BufferDesc.DebugName         = Template->Desc.Name + "_ubo";

        Instance->UniformBuffer = Device->createBuffer(BufferDesc);
        if (!Instance->UniformBuffer) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s' UBO 创建失败\n",
                         Template->Desc.Name.c_str());
            return nullptr;
        }
        if (!UploadUniforms(*Instance->UniformBuffer, *Template, *Instance)) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s' UBO map 失败\n",
                         Template->Desc.Name.c_str());
            return nullptr;
        }

        std::shared_ptr<rhi::RBindGroupLayout> GroupLayout = layout(Library, Instance->Template);
        if (!GroupLayout) {
            return nullptr;
        }

        rhi::BindGroupDescriptor GroupDesc;
        GroupDesc.Layout = GroupLayout;
        // set0/binding0: 实例私有 UBO 整段。
        GroupDesc.Entries.push_back(
            { 0, 0, rhi::BufferBinding{ Instance->UniformBuffer, 0, Template->UniformSize } });
        GroupDesc.DebugName = Template->Desc.Name + "_material";

        Instance->BindGroup = Device->createBindGroup(GroupDesc);
        if (!Instance->BindGroup) {
            return nullptr;              // BindGeneration 未更新 → 下次 bind 重试
        }
        Instance->BindGeneration = Impl->Generation;
    } else if (Instance->Dirty) {
        // 世代一致且参数脏: 仅重写 UBO 内容, 绑定组复用。
        if (!UploadUniforms(*Instance->UniformBuffer, *Template, *Instance)) {
            return nullptr;              // Dirty 保留 → 下次 bind 重试
        }
    }

    Instance->Dirty = false;
    return Instance->BindGroup;
}

void MaterialBinder::invalidateDeviceResources() noexcept
{
    // 清空布局缓存并推进世代; 实例的 UBO/绑定组由后续 bind() 按世代惰性重建,
    // CPU 侧参数值(Dirty/Version/Values)保留。
    Impl->Layouts.clear();
    ++Impl->Generation;
}

} // namespace pictor::mirfak::material
