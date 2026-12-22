// ============================================================================
// MaterialBinder.cpp — 材质运行时绑定: 实例私有 UBO 打包 + RBindGroup
// ============================================================================
//
// bind() 保证实例 uniform 段与绑定组就绪:
//   * 世代不符(BindGeneration != Generation, 设备失效)或缺 GPU 缓存
//     → 全量重建 UBO + 绑定组;
//   * 同世代仅 Dirty(值槽) → 重写 UBO 内容(map/memcpy/unmap), 复用绑定组;
//   * 同世代仅 TexturesDirty(纹理槽) → 重建绑定组(UBO 内容不变, 缓冲复用)。
// UBO 为 CPUToGPU 持久映射缓冲, 按模板 ParamOffset/打包规则逐参数写入;
// 值槽为 std::array<float,16>(有效字节 = packedSizeOf), Mat4 按列主序 64B
// 整段拷贝(每列 16B, std140 矩阵布局, 与 HLSL float4x4 一致)。
// 绑定组条目 = 实例 UBO(binding 取清单 UniformBuffer 条目) + 纹理参数的
// CombinedImageSampler(位置取清单 ManifestParam.Set/Binding; P1 仅 set0;
// 未绑定纹理的槽跳过写入 —— 当前 HLSL 未采样, 安全)。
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

// 与 Material.cpp 约定的哨兵: 模板创建时被跳过的参数槽位(含全部绑定类参数)。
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
            continue;                    // 模板创建时被跳过的参数(含全部绑定类参数)
        }
        uint32_t const Size = packedSizeOf(Template.Desc.Params[I].Type);
        if (Size == 0) {
            continue;
        }
        // 值槽为 std::array<float,16>, 有效字节 = packedSizeOf(Type):
        // 标量写前 4B(x), Vec3 写前 12B(xyz), Vec4 写 16B, Mat4 写 64B
        // (列主序 4 列 × 16B, std140 矩阵布局); 整型参数按位拷贝 float 槽(沿用 v1 简化)。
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

// 从清单 LayoutEntries 取 UniformBuffer 条目的 binding 号(无 → false)。
bool FindUniformBufferBinding(shaders::ShaderManifest const& Manifest, uint32_t& OutBinding) noexcept
{
    for (rhi::BindGroupLayoutEntry const& Entry : Manifest.LayoutEntries) {
        if (Entry.Type == rhi::EDescriptorType::UniformBuffer) {
            OutBinding = Entry.Binding;
            return true;
        }
    }
    return false;
}

// 把实例纹理槽写进绑定组条目(set0 组合图像采样器); 不可写入的槽警告并跳过。
void AppendTextureBindings(MaterialTemplate const& Template, MaterialInstance const& Instance,
                           std::vector<rhi::BindGroupEntry>& Entries) noexcept
{
    shaders::ShaderManifest const* Manifest = Template.Manifest;
    if (!Manifest) {
        return;
    }
    size_t const Count = Template.Desc.Params.size() < Instance.Textures.size()
                             ? Template.Desc.Params.size()
                             : Instance.Textures.size();
    for (size_t I = 0; I < Count; ++I) {
        ParamDefault const& Param = Template.Desc.Params[I];
        if (!shaders::isTextureParam(Param.Type)) {
            continue;
        }
        shaders::ManifestParam const* ManifestParam = Manifest->findParam(Param.Name);
        if (!ManifestParam) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 纹理参数 '%s' 不在清单中, 跳过写入\n",
                         Template.Desc.Name.c_str(), Param.Name.c_str());
            continue;
        }
        if (ManifestParam->Set != 0) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 纹理参数 '%s' 位于 set%u(binding %u), "
                                 "P1 仅管理 set0, 跳过写入\n",
                         Template.Desc.Name.c_str(), Param.Name.c_str(),
                         ManifestParam->Set, ManifestParam->Binding);
            continue;
        }
        bool Covered = false;
        for (rhi::BindGroupLayoutEntry const& Entry : Manifest->LayoutEntries) {
            if (Entry.Binding == ManifestParam->Binding) {
                Covered = true;
                break;
            }
        }
        if (!Covered) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 纹理参数 '%s' 的 binding %u "
                                 "未被清单 LayoutEntries 覆盖, 跳过写入\n",
                         Template.Desc.Name.c_str(), Param.Name.c_str(), ManifestParam->Binding);
            continue;
        }
        std::shared_ptr<rhi::RTexture> const& Texture = Instance.Textures[I];
        if (!Texture || !Texture->getImageView() || !Texture->getSampler()) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 纹理参数 '%s' 未绑定纹理, "
                                 "跳过该绑定写入(当前 HLSL 未采样, 安全)\n",
                         Template.Desc.Name.c_str(), Param.Name.c_str());
            continue;
        }
        Entries.push_back({ ManifestParam->Binding, 0,
                            rhi::CombinedImageSamplerBinding{ Texture->getImageView(), Texture->getSampler() } });
    }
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

    // 按清单 LayoutEntries(set0 = 实例 UBO + 材质级纹理槽)建布局并缓存。
    rhi::BindGroupLayoutDescriptor Desc;
    Desc.Entries   = Template->Manifest->LayoutEntries;
    Desc.DebugName = Template->Desc.Name + "_material_layout";

    // 契约校验(每模板一次): 清单纹理参数须位于 set0 且绑定被 LayoutEntries 覆盖,
    // 否则 Binder 无法写入该槽(违规仅警告, 绑定组构建时按条目过滤, 不崩溃)。
    for (shaders::ManifestParam const& Param : Template->Manifest->Params) {
        if (!shaders::isTextureParam(Param.Type)) {
            continue;
        }
        if (Param.Set != 0) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 清单纹理参数 '%s' 位于 set%u(binding %u), "
                                 "P1 仅管理 set0\n",
                         Template->Desc.Name.c_str(), Param.Name.c_str(), Param.Set, Param.Binding);
            continue;
        }
        bool Covered = false;
        for (rhi::BindGroupLayoutEntry const& Entry : Desc.Entries) {
            if (Entry.Binding == Param.Binding) {
                Covered = true;
                break;
            }
        }
        if (!Covered) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 清单纹理参数 '%s' 的 binding %u "
                                 "未被 LayoutEntries 覆盖\n",
                         Template->Desc.Name.c_str(), Param.Name.c_str(), Param.Binding);
        }
    }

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

    // 模板可用绑定: 值类参数进 UBO; 纹理参数进组合图像采样器条目。
    bool const HasUniforms = Template->UniformSize > 0;
    bool HasTextures = false;
    for (ParamDefault const& Param : Template->Desc.Params) {
        if (shaders::isTextureParam(Param.Type)) {
            HasTextures = true;
            break;
        }
    }
    if (!HasUniforms && !HasTextures) {
        std::fprintf(stderr, "[MaterialBinder] 模板 '%s' 无可用参数(无 UBO 且无纹理槽), 无法绑定\n",
                     Template->Desc.Name.c_str());
        return nullptr;
    }

    // 按 (UBO 条目 + 纹理条目) 构建绑定组; 失败返回 nullptr。
    auto BuildBindGroup = [&]() -> std::shared_ptr<rhi::RBindGroup> {
        std::shared_ptr<rhi::RBindGroupLayout> GroupLayout = layout(Library, Instance->Template);
        if (!GroupLayout) {
            return nullptr;
        }
        rhi::BindGroupDescriptor GroupDesc;
        GroupDesc.Layout = GroupLayout;
        if (HasUniforms) {
            uint32_t UboBinding = 0;
            if (!FindUniformBufferBinding(*Template->Manifest, UboBinding)) {
                std::fprintf(stderr, "[MaterialBinder] 模板 '%s' 清单 LayoutEntries 缺少 "
                                     "UniformBuffer 条目, 无法绑定\n",
                             Template->Desc.Name.c_str());
                return nullptr;
            }
            GroupDesc.Entries.push_back(
                { UboBinding, 0, rhi::BufferBinding{ Instance->UniformBuffer, 0, Template->UniformSize } });
        }
        AppendTextureBindings(*Template, *Instance, GroupDesc.Entries);
        GroupDesc.DebugName = Template->Desc.Name + "_material";
        return Device->createBindGroup(GroupDesc);
    };

    // 世代不符(设备失效)或 GPU 缓存缺失 → 全量重建 UBO + 绑定组。
    bool const Stale = (Instance->BindGeneration != Impl->Generation)
                       || (HasUniforms && !Instance->UniformBuffer) || !Instance->BindGroup;
    if (Stale) {
        if (HasUniforms) {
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
        }

        Instance->BindGroup = BuildBindGroup();
        if (!Instance->BindGroup) {
            return nullptr;              // BindGeneration 未更新 → 下次 bind 重试
        }
        Instance->BindGeneration = Impl->Generation;
    } else {
        if (Instance->TexturesDirty) {
            // 世代一致且纹理槽脏: 重建绑定组; 若值槽同时脏, 先重写 UBO。
            if (Instance->Dirty && HasUniforms
                && !UploadUniforms(*Instance->UniformBuffer, *Template, *Instance)) {
                return nullptr;          // 双脏标记保留 → 下次 bind 重试
            }
            Instance->BindGroup = BuildBindGroup();
            if (!Instance->BindGroup) {
                return nullptr;          // TexturesDirty 保留 → 下次 bind 重试
            }
        } else if (Instance->Dirty && HasUniforms) {
            // 世代一致且仅值槽脏: 仅重写 UBO 内容, 绑定组复用。
            if (!UploadUniforms(*Instance->UniformBuffer, *Template, *Instance)) {
                return nullptr;          // Dirty 保留 → 下次 bind 重试
            }
        }
    }

    Instance->Dirty = false;
    Instance->TexturesDirty = false;
    return Instance->BindGroup;
}

void MaterialBinder::invalidateDeviceResources() noexcept
{
    // 清空布局缓存并推进世代; 实例的 UBO/绑定组由后续 bind() 按世代惰性重建,
    // CPU 侧参数值(Dirty/Version/Values/Textures)保留。
    Impl->Layouts.clear();
    ++Impl->Generation;
}

} // namespace pictor::mirfak::material
