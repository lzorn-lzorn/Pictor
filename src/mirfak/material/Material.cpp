// ============================================================================
// Material.cpp — 材质库: 模板创建(清单校验 + std140 打包)、实例、参数写入
// ============================================================================
//
// 打包规则(与 HLSL 常量缓冲的 std140 布局约定一致):
//   packedSizeOf / packedAlignOf:
//     Float/Int/UInt/Bool = (4, 4); Vec2 = (8, 8); Vec3 = (12, 16);
//     Vec4 = (16, 16); Mat4 = (64, 16);
//     纹理/采样器/StorageBuffer 不参与 UBO 打包 → (0, 0)。
//   createTemplate 按 Desc.Params 声明序打包:
//     offset = alignUp(当前, alignOf) → 记录 ParamOffset[i] → offset += sizeOf。
//     未通过清单校验(名字缺失/类型不符/不可打包)的参数记哨兵 ParamOffsetInvalid。
//
// v1 限制: Values 每参数只有 array<float, 4> 值槽, Mat4 无值槽语义 —
//   MaterialBinder 打包时对 Mat4 槽写 0(默认值未提供); setFloat/setVec4 拒绝 Mat4。

#include <mirfak/material/Material.hpp>

#include <cstdio>

namespace pictor::mirfak::material {

namespace {

// 未通过清单校验的参数在 ParamOffset 中记录的哨兵值(与 MaterialBinder.cpp 约定一致)。
constexpr uint32_t ParamOffsetInvalid = ~0u;

// 2 的幂对齐(对齐值均为 2 的幂, 等价于向上取整除法)。
constexpr uint32_t AlignUp(uint32_t Value, uint32_t Alignment) noexcept
{
    return (Value + Alignment - 1) & ~(Alignment - 1);
}

} // namespace

uint32_t packedSizeOf(shaders::EParamType Type) noexcept
{
    switch (Type) {
    case shaders::EParamType::Float:
    case shaders::EParamType::Int:
    case shaders::EParamType::UInt:
    case shaders::EParamType::Bool:
        return 4;
    case shaders::EParamType::Vec2:
        return 8;
    case shaders::EParamType::Vec3:
        return 12;
    case shaders::EParamType::Vec4:
        return 16;
    case shaders::EParamType::Mat4:
        return 64;
    // 绑定类参数不进 UBO
    case shaders::EParamType::Texture2D:
    case shaders::EParamType::TextureCube:
    case shaders::EParamType::Sampler:
    case shaders::EParamType::StorageBuffer:
        return 0;
    }
    return 0;
}

uint32_t packedAlignOf(shaders::EParamType Type) noexcept
{
    switch (Type) {
    case shaders::EParamType::Float:
    case shaders::EParamType::Int:
    case shaders::EParamType::UInt:
    case shaders::EParamType::Bool:
        return 4;
    case shaders::EParamType::Vec2:
        return 8;
    case shaders::EParamType::Vec3:
    case shaders::EParamType::Vec4:
    case shaders::EParamType::Mat4:
        return 16;
    // 绑定类参数不进 UBO
    case shaders::EParamType::Texture2D:
    case shaders::EParamType::TextureCube:
    case shaders::EParamType::Sampler:
    case shaders::EParamType::StorageBuffer:
        return 0;
    }
    return 0;
}

MaterialTemplateHandle MaterialLibrary::createTemplate(MaterialTemplateDesc const& Desc)
{
    shaders::ShaderManifest const* Manifest = shaders::findBuiltinManifest(Desc.Shader);
    if (!Manifest) {
        std::fprintf(stderr,
                     "[MaterialLibrary] 模板 '%s': 未知内建着色器 '%s', 创建失败\n",
                     Desc.Name.c_str(), Desc.Shader.c_str());
        return {};                       // 无效句柄
    }

    MaterialTemplate Tmpl;
    Tmpl.Desc     = Desc;
    Tmpl.Manifest = Manifest;
    Tmpl.ParamOffset.reserve(Desc.Params.size());

    uint32_t Offset = 0;
    for (ParamDefault const& Param : Desc.Params) {
        // 按名找清单参数并校验类型; 未通过 → 警告并跳过(记哨兵)。
        shaders::ManifestParam const* ManifestParam = Manifest->findParam(Param.Name);
        if (!ManifestParam || ManifestParam->Type != Param.Type) {
            std::fprintf(stderr,
                         "[MaterialLibrary] 模板 '%s': 参数 '%s' 未通过清单校验"
                         "(名字不存在或类型不符), 跳过\n",
                         Desc.Name.c_str(), Param.Name.c_str());
            Tmpl.ParamOffset.push_back(ParamOffsetInvalid);
            continue;
        }
        uint32_t const Align = packedAlignOf(Param.Type);
        uint32_t const Size  = packedSizeOf(Param.Type);
        if (Align == 0 || Size == 0) {
            std::fprintf(stderr,
                         "[MaterialLibrary] 模板 '%s': 参数 '%s' 类型不可打包, 跳过\n",
                         Desc.Name.c_str(), Param.Name.c_str());
            Tmpl.ParamOffset.push_back(ParamOffsetInvalid);
            continue;
        }
        Offset = AlignUp(Offset, Align);
        Tmpl.ParamOffset.push_back(Offset);
        Offset += Size;
    }
    Tmpl.UniformSize = Offset;
    return Templates.create(std::move(Tmpl));
}

MaterialInstanceHandle MaterialLibrary::createInstance(MaterialTemplateHandle Template)
{
    MaterialTemplate const* Tmpl = Templates.get(Template);
    if (!Tmpl) {
        return {};                       // 模板无效(句柄失效)
    }
    MaterialInstance Inst;
    Inst.Template = Template;
    Inst.Values.reserve(Tmpl->Desc.Params.size());
    for (ParamDefault const& Param : Tmpl->Desc.Params) {
        Inst.Values.push_back(Param.Value);   // 复制模板默认值
    }
    Inst.Dirty = true;
    return Instances.create(std::move(Inst));
}

MaterialTemplate* MaterialLibrary::get(MaterialTemplateHandle TemplateHandle) noexcept
{
    return Templates.get(TemplateHandle);
}

MaterialTemplate const* MaterialLibrary::get(MaterialTemplateHandle TemplateHandle) const noexcept
{
    return Templates.get(TemplateHandle);
}

MaterialInstance* MaterialLibrary::get(MaterialInstanceHandle InstanceHandle) noexcept
{
    return Instances.get(InstanceHandle);
}

MaterialInstance const* MaterialLibrary::get(MaterialInstanceHandle InstanceHandle) const noexcept
{
    return Instances.get(InstanceHandle);
}

uint32_t MaterialLibrary::paramIndex(MaterialInstanceHandle InstanceHandle, std::string_view Name) const
{
    MaterialInstance const* Instance = Instances.get(InstanceHandle);
    if (!Instance) {
        return infra::HandleInvalidIndex;
    }
    MaterialTemplate const* Template = Templates.get(Instance->Template);
    if (!Template) {
        return infra::HandleInvalidIndex;
    }
    // 模板参数表(Desc.Params)线性查找; 表即实例 Values 的索引空间。
    for (uint32_t I = 0; I < Template->Desc.Params.size(); ++I) {
        if (Template->Desc.Params[I].Name == Name) {
            return I;
        }
    }
    return infra::HandleInvalidIndex;
}

bool MaterialLibrary::setFloat(MaterialInstanceHandle InstanceHandle, std::string_view Name, float Value)
{
    uint32_t const Index = paramIndex(InstanceHandle, Name);
    if (Index == infra::HandleInvalidIndex) {
        return false;
    }
    MaterialInstance* Instance = Instances.get(InstanceHandle);
    MaterialTemplate* Template = Templates.get(Instance->Template);
    if (!Instance || !Template || Index >= Template->ParamOffset.size()
        || Template->ParamOffset[Index] == ParamOffsetInvalid) {
        return false;                    // 参数在模板创建时被跳过
    }
    if (Template->Desc.Params[Index].Type == shaders::EParamType::Mat4) {
        return false;                    // v1: Mat4 无值槽语义(绑定层写 0)
    }
    Instance->Values[Index][0] = Value;  // 标量写 x 分量
    Instance->Dirty = true;
    ++Instance->Version;
    return true;
}

bool MaterialLibrary::setVec4(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                              std::array<float, 4> const& Value)
{
    uint32_t const Index = paramIndex(InstanceHandle, Name);
    if (Index == infra::HandleInvalidIndex) {
        return false;
    }
    MaterialInstance* Instance = Instances.get(InstanceHandle);
    MaterialTemplate* Template = Templates.get(Instance->Template);
    if (!Instance || !Template || Index >= Template->ParamOffset.size()
        || Template->ParamOffset[Index] == ParamOffsetInvalid) {
        return false;
    }
    if (Template->Desc.Params[Index].Type == shaders::EParamType::Mat4) {
        return false;                    // v1: Mat4 无值槽语义(绑定层写 0)
    }
    Instance->Values[Index] = Value;
    Instance->Dirty = true;
    ++Instance->Version;
    return true;
}

void MaterialLibrary::clear() noexcept
{
    // 清空模板与实例池(GPU 侧缓存由 MaterialBinder::invalidateDeviceResources 负责)。
    Templates.clear();
    Instances.clear();
}

} // namespace pictor::mirfak::material
