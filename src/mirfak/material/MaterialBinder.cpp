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
// 绑定组条目 = 实例 UBO(binding 取清单 MaterialUboBinding —— 材质专用 UBO
// 槽, H9) + 纹理参数的 CombinedImageSampler(位置取清单 ManifestParam.Set/
// Binding; P1 仅 set0; 未绑定纹理的槽跳过写入 —— 当前 HLSL 未采样, 安全)。
// H9 契约: 清单无材质专用 UBO(MaterialUboBinding == ~0u; scene_unlit 的
// LayoutEntries UBO 条目是 Frame/Lights 场景常量)时 bind() 一次性告警并
// 返回 nullptr —— 绝不把实例 UBO 顶替 Frame 槽(布局冲突/覆盖帧数据)。
// 设备失效: invalidateDeviceResources() 清布局缓存并递增世代;
// 实例 GPU 字段由后续 bind() 按世代惰性重建(CPU 值保留)。

// 注: TextureRegistry.hpp 必须先于 MaterialBinder.hpp 包含 —— 其链上
// (Export.hpp/Rhi.hpp)先于后续标准头展开, 避免模块扫描下 std::hash 主模板
// 在 <unordered_set> 展开前被隐式声明的包含序问题。
#include <mirfak/core/TextureRegistry.hpp>

#include <mirfak/material/MaterialBinder.hpp>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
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

// 修复 H9/v2: 取材质专用 UBO 的 set/binding(清单 MaterialSet/MaterialUboBinding,
// ShaderReflect 按 UBO 变量名约定反射; v2 起材质可位于任意 set)。无(哨兵 ~0u)
// 返回 false —— bind() 据此中止, 绝不退化为"取清单第一个 UniformBuffer 条目"
// (那会把实例 UBO 顶到 Frame 槽)。
bool FindMaterialUniformBufferBinding(shaders::ShaderManifest const& Manifest, uint32_t& OutBinding) noexcept
{
    if (Manifest.MaterialUboBinding == ~0u || Manifest.MaterialSet == ~0u) {
        return false;
    }
    // 交叉校验: 该 binding 必须确为材质集合布局中的 UniformBuffer 条目。
    for (rhi::BindGroupLayoutEntry const& Entry : Manifest.MaterialLayoutEntries) {
        if (Entry.Binding == Manifest.MaterialUboBinding
            && Entry.Type == rhi::EDescriptorType::UniformBuffer) {
            OutBinding = Entry.Binding;
            return true;
        }
    }
    return false;
}

// 把实例纹理槽写进绑定组条目(材质集合内组合图像采样器; v2 任意 set);
// 不可写入的槽警告并跳过。名字绑定的槽(TextureNames 非空、Textures 空)
// 经纹理注册表按名解析落地(惰性绑定; 解析失败跳过, 下帧重试)。
// 缺省纹理名(1x1 白图; 注册进 TextureRegistry, 渲染线程 find 解析)。
// 材质模板声明了纹理参数但实例未绑定纹理时用它占位 —— 描述符必须有效
// (Vulkan: 着色器静态声明的采样器即使动态分支不采样, 绑定组也必须有
// 有效描述符, 否则校验层每 draw 报错且驱动行为未定义)。
inline constexpr std::string_view DefaultTextureName = "__pictor_default_white";

void AppendTextureBindings(MaterialTemplate const& Template, MaterialInstance& Instance,
                           TextureRegistry* Textures,
                           std::vector<rhi::BindGroupEntry>& Entries, bool& AllResolved) noexcept
{
    shaders::ShaderManifest const* Manifest = Template.Manifest;
    if (!Manifest || Manifest->MaterialSet == ~0u) {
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
        // 惰性绑定: 纹理槽空 → 经注册表按名解析(仅渲染线程; 注册表 find
        // 互斥保护, 与帧首 drain 串行于同一线程)。名字槽为空(材质本身没有
        // 该贴图) → 退到缺省白图, 保证描述符有效。
        if (!Instance.Textures[I] && Textures) {
            if (I >= Instance.TextureNames.size()) {
                Instance.TextureNames.resize(I + 1);
            }
            if (Instance.TextureNames[I].empty()) {
                Instance.TextureNames[I] = std::string(DefaultTextureName);
            }
            Instance.Textures[I] = Textures->find(Instance.TextureNames[I]);
        }
        shaders::ManifestParam const* ManifestParam = Manifest->findParam(Param.Name);
        if (!ManifestParam) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 纹理参数 '%s' 不在清单中, 跳过写入\n",
                         Template.Desc.Name.c_str(), Param.Name.c_str());
            continue;
        }
        if (ManifestParam->Set != Manifest->MaterialSet) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 纹理参数 '%s' 位于 set%u(binding %u), "
                                 "材质集合为 set%u, 跳过写入\n",
                         Template.Desc.Name.c_str(), Param.Name.c_str(),
                         ManifestParam->Set, ManifestParam->Binding, Manifest->MaterialSet);
            continue;
        }
        bool Covered = false;
        for (rhi::BindGroupLayoutEntry const& Entry : Manifest->MaterialLayoutEntries) {
            if (Entry.Binding == ManifestParam->Binding) {
                Covered = true;
                break;
            }
        }
        if (!Covered) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 纹理参数 '%s' 的 binding %u "
                                 "未被清单材质集合布局覆盖, 跳过写入\n",
                         Template.Desc.Name.c_str(), Param.Name.c_str(), ManifestParam->Binding);
            continue;
        }
        std::shared_ptr<rhi::RTexture> const& Texture = Instance.Textures[I];
        if (!Texture || !Texture->getImageView() || !Texture->getSampler()) {
            // 纹理尚未就绪(缺省白图等注册表 drain 创建): 标记未就绪, 本帧
            // 不构建该绑定组(调用方回落默认材质组), 下一帧重试。
            AllResolved = false;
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
    // 已告警"无材质 UBO"的模板集合(H9: 一次性告警降噪)。
    std::unordered_set<MaterialTemplateHandle, infra::HandleHasher<MaterialTemplateTag>>
        WarnedNoMaterialUbo;
    // 世代计数器: 设备失效时递增; 实例 BindGeneration 与它不符 → 重建 GPU 缓存。
    uint64_t Generation{1};
    // 缺省白图是否已投递给注册表(设备失效后需重新投递)。
    bool DefaultTextureRegistered{false};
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

    // 按清单材质集合布局(MaterialLayoutEntries, v2 任意 set)建布局并缓存;
    // 与场景管线固定集合布局的条目一致(同一清单反射), 布局兼容。
    rhi::BindGroupLayoutDescriptor Desc;
    Desc.Entries   = Template->Manifest->MaterialLayoutEntries;
    Desc.DebugName = Template->Desc.Name + "_material_layout";

    // 契约校验(每模板一次): 清单纹理参数须位于材质集合且绑定被集合布局覆盖,
    // 否则 Binder 无法写入该槽(违规仅警告, 绑定组构建时按条目过滤, 不崩溃)。
    for (shaders::ManifestParam const& Param : Template->Manifest->Params) {
        if (!shaders::isTextureParam(Param.Type)) {
            continue;
        }
        if (Param.Set != Template->Manifest->MaterialSet) {
            std::fprintf(stderr, "[MaterialBinder] 模板 '%s': 清单纹理参数 '%s' 位于 set%u(binding %u), "
                                 "材质集合为 set%u\n",
                         Template->Desc.Name.c_str(), Param.Name.c_str(), Param.Set, Param.Binding,
                         Template->Manifest->MaterialSet);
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
                                 "未被材质集合布局覆盖\n",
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
                                                       MaterialInstanceHandle InstanceHandle,
                                                       TextureRegistry* Textures)
{
    MaterialInstance* Instance = Library.get(InstanceHandle);
    if (!Instance) {
        return nullptr;
    }
    MaterialTemplate* Template = Library.get(Instance->Template);
    if (!Template || !Template->Manifest) {
        return nullptr;                  // 模板/清单失效
    }

    // 世代不符(设备失效)时名字绑定的纹理槽须重新解析(旧设备纹理对象作废;
    // 注册表已清空则 find 返回 nullptr → 该槽跳过绑定, 由调用方兜底默认图)。
    if (Instance->BindGeneration != Impl->Generation) {
        for (size_t I = 0; I < Instance->TextureNames.size() && I < Instance->Textures.size(); ++I) {
            if (!Instance->TextureNames[I].empty()) {
                Instance->Textures[I].reset();
            }
        }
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

    // 修复 H9: 值类参数需要材质专用 UBO 槽(清单 MaterialUboBinding)。当前
    // scene_unlit/scene_line 没有材质 UBO —— 其 LayoutEntries 的 UniformBuffer
    // 条目是 Frame/Lights 场景常量, 顶替绑定会布局冲突/覆盖帧数据。缺失即
    // 一次性告警并中止, 绝不回退到"首个 UniformBuffer 条目"。
    uint32_t MaterialUboBinding = ~0u;
    if (HasUniforms && !FindMaterialUniformBufferBinding(*Template->Manifest, MaterialUboBinding)) {
        if (Impl->WarnedNoMaterialUbo.insert(Instance->Template).second) {
            std::fprintf(stderr,
                         "[MaterialBinder] 模板 '%s': 材质 UBO 未在着色器中定义, 材质绑定中止"
                         "(H9: 待 scene_unlit 增加专用材质 UBO 绑定后启用)\n",
                         Template->Desc.Name.c_str());
        }
        return nullptr;
    }

    // 缺省白图注册(一次; 渲染线程帧首 drain 落地)。材质有纹理参数但实例无
    // 贴图时用它占位, 保证采样器描述符始终有效(见 AppendTextureBindings)。
    if (Textures && !Impl->DefaultTextureRegistered) {
        Textures->registerTexture(std::string(DefaultTextureName), 1, 1,
                                  std::vector<uint8_t>{255, 255, 255, 255}, false);
        Impl->DefaultTextureRegistered = true;
    }

    // 按 (材质 UBO 条目 + 纹理条目) 构建绑定组; 失败/纹理未就绪返回 nullptr。
    auto BuildBindGroup = [&]() -> std::shared_ptr<rhi::RBindGroup> {
        std::shared_ptr<rhi::RBindGroupLayout> GroupLayout = layout(Library, Instance->Template);
        if (!GroupLayout) {
            return nullptr;
        }
        rhi::BindGroupDescriptor GroupDesc;
        GroupDesc.Layout = GroupLayout;
        if (HasUniforms) {
            // H9: binding 取材质专用 UBO(见上方 FindMaterialUniformBufferBinding)。
            GroupDesc.Entries.push_back(
                { MaterialUboBinding, 0, rhi::BufferBinding{ Instance->UniformBuffer, 0, Template->UniformSize } });
        }
        bool AllResolved = true;
        AppendTextureBindings(*Template, *Instance, Textures, GroupDesc.Entries, AllResolved);
        if (!AllResolved) {
            return nullptr;   // 纹理缺省槽尚未就绪 → 下次 bind 重试(调用方回落默认材质组)
        }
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
    // 名字绑定的槽位未解析成功(注册表尚未就绪/设备失效后未重建)→ 保脏
    // 重试, 下一帧 bind 重建绑定组补全槽位。
    bool AnyNamePending = false;
    for (size_t I = 0; I < Instance->TextureNames.size() && I < Instance->Textures.size(); ++I) {
        if (!Instance->TextureNames[I].empty() && !Instance->Textures[I]) {
            AnyNamePending = true;
            break;
        }
    }
    Instance->TexturesDirty = AnyNamePending;
    return Instance->BindGroup;
}

void MaterialBinder::invalidateDeviceResources() noexcept
{
    // 清空布局缓存并推进世代; 实例的 UBO/绑定组由后续 bind() 按世代惰性重建,
    // CPU 侧参数值(Dirty/Version/Values/Textures)保留。
    Impl->Layouts.clear();
    Impl->DefaultTextureRegistered = false;
    ++Impl->Generation;
}

} // namespace pictor::mirfak::material
