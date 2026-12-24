// ============================================================================
// Material.cpp — 材质库: 模板创建(清单校验 + 清单偏移打包)、实例、参数写入
// ============================================================================
//
// 打包规则(修复 C4, 与 ShaderReflect 反射真值一致):
//   ParamOffset[i] = 清单 ManifestParam::Offset(SPIR-V Offset 装饰真值; 多 UBO
//     时各偏移从各自 UBO 头起)。打包不再按声明序重算 std140 偏移 —— 声明序
//     不影响布局。
//   UniformSize = max(Offset + packedSizeOf(Type))(值类参数)。
//   packedSizeOf / packedAlignOf(供值槽有效字节与测试契约):
//     Float/Int/UInt/Bool = (4, 4); Vec2 = (8, 8); Vec3 = (12, 16);
//     Vec4 = (16, 16); Mat4 = (64, 16);
//     绑定类参数(纹理/采样器/StorageBuffer)不参与 UBO 打包 → (0, 0)。
//   未通过清单校验(名字缺失/类型不符)的参数记哨兵 ParamOffsetInvalid;
//   绑定类参数通过清单校验后同样记哨兵(不进 UBO), 其 Set/Binding 由
//   MaterialBinder 按清单解析为组合图像采样器条目写入。
// 已知语义: 模板若混用不同 (Set,Binding) UBO 的参数, 偏移会重叠 —— 实例
//   UBO 是跨 UBO 的"值视图"(v1 契约), H9 落地时由 MaterialBinder 按
//   (Set,Binding) 分流; 混用模板打印一次性告警。
//
// P1 值槽语义: Values 每参数为 std::array<float,16>(64B = 打包尺寸上限),
//   有效字节 = packedSizeOf(Type); Mat4 为列主序 16 分量, Binder 按 64B
//   整段拷贝(每列 16B 对齐, std140 矩阵布局)。setFloat/setVec4 写前导分量,
//   setMat4 写 16 分量; setTexture/getTexture 操作纹理槽(仅纹理类参数)。
//
// W5 线程归属(报告 §5.2 方案 A, 与方案 B 不混用): 待定通道启用时 set*
//   仅入队(PendingMaterialParams, 游戏/逻辑线程调用), applyPending 渲染
//   线程帧首排空全部实例队列、按入队序落地值槽/纹理槽并标 Dirty/
//   TexturesDirty; 通道未启用(单线程离线路径)时 set* 直接落地 —— 既有
//   同步调用语义不变。
//
// 线程安全论证(逐条):
//   1. 队列是唯一跨线程共享点: 生产端(游戏线程)只调 tryPush, 消费端(渲染
//      线程)只调 tryPop; MPMCQueue 槽位序号协议(acquire/release)保证发布
//      与认领互斥, 单元格一经认领即归消费者独占 —— 无撕裂读写。
//   2. 值槽/纹理槽/脏标记/版本仅渲染线程写: 装配期单线程写默认值, 稳态由
//      applyPending 落地 + MaterialBinder 消费; 游戏线程不写这些字段
//      (getTexture 只读已落地槽位, 与落地并发时返回值未定义)。
//   3. Templates/Instances 池: 装配期单线程 create/destroy/clear, 稳态两
//      线程只读 get; 世代句柄使陈旧句柄返回 nullptr, 无悬垂访问。
//   4. PendingChannelEnabled 开关与实例 Pending 指针: 装配期写、之后跨
//      线程只读, 无并发写。
//   5. 队满策略: 丢新命令(返回值 false 即契约), 不降级为直写值槽 —— 直写
//      会引入游戏线程对值槽的并发写竞态; 参数保持上一落地值, 语义安全。
//   6. 同参数多条命令: 单消费者按 FIFO 排空, 按序应用、末条生效; 契约生产
//      端为单一逻辑线程, 多生产者入队顺序未定义(MPMC 语义)。

#include <mirfak/material/Material.hpp>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <initializer_list>
#include <mutex>
#include <unordered_set>
#include <utility>

namespace pictor::mirfak::material {

namespace {

// 未通过清单校验的参数在 ParamOffset 中记录的哨兵值(与 MaterialBinder.cpp 约定一致)。
// 绑定类参数(纹理等)通过清单校验后同样记哨兵 —— 不进 UBO, 绑定位置见清单 Set/Binding。
constexpr uint32_t ParamOffsetInvalid = ~0u;

// 一次性告警(修复 M4/C4): 同一 (模板指针, 参数槽位) 的告警只打印一次, 避免
// 每帧 set* 刷屏。静态集合跨模板池生命周期, clear() 后地址复用可能漏报 ——
// 仅诊断降噪语义, 可接受。set* 可能由游戏线程调用, 集合需互斥保护。
// 注: 非 noexcept —— 集合首次扩容可能抛 bad_alloc, 交给调用方(不终止)。
void WarnOnce(void const* TemplatePtr, uint32_t ParamIndex, char const* Format, ...)
{
    static std::mutex Mutex;
    static std::unordered_set<uint64_t> Warned;
    uint64_t const Key = (reinterpret_cast<uint64_t>(TemplatePtr) << 32)
                         | static_cast<uint64_t>(ParamIndex);
    std::lock_guard Lock(Mutex);
    if (!Warned.insert(Key).second) {
        return;
    }
    std::va_list Args;
    va_start(Args, Format);
    std::vfprintf(stderr, Format, Args);
    va_end(Args);
}

// 值类写入的类型契约校验(修复 M4): 经模板的 Manifest 查参数类型, 与写入
// 接口的语义匹配才放行; 类型不符一次性告警并忽略写入(返回值 false)。
// 清单不含该参数(测试/旧路径)时退回模板声明类型 —— 保持现有行为。
// 契约: setFloat 接受非矩阵值类(写前导分量); setVec4 接受 Vec2/Vec3/Vec4;
// setMat4 仅 Mat4。
bool CheckValueType(MaterialTemplate const& Template, uint32_t Index, char const* SetterName,
                    std::initializer_list<shaders::EParamType> Allowed)
{
    if (Index >= Template.Desc.Params.size()) {
        return false;
    }
    // 清单类型优先(与 createTemplate 校验同源); 清单不含该参数时退回模板类型。
    shaders::EParamType Type = Template.Desc.Params[Index].Type;
    if (Template.Manifest) {
        if (shaders::ManifestParam const* ManifestParam =
                Template.Manifest->findParam(Template.Desc.Params[Index].Name);
            ManifestParam != nullptr) {
            Type = ManifestParam->Type;
        }
    }
    for (shaders::EParamType AllowedType : Allowed) {
        if (Type == AllowedType) {
            return true;
        }
    }
    // 一次性告警(见 WarnOnce; 游戏线程 set* 与诊断共享互斥)。
    WarnOnce(&Template, Index,
             "[MaterialLibrary] %s: 模板 '%s' 的参数 '%s' 类型与写入接口不符, 忽略写入\n",
             SetterName, Template.Desc.Name.c_str(), Template.Desc.Params[Index].Name.c_str());
    return false;
}

// 落地一条待定命令到实例槽位(仅渲染线程调用; applyPending 与同步路径共用
// 同一套落地语义): 值类命令按写入宽度写 Values 并置 Dirty, 纹理命令整槽
// 替换 Textures 并置 TexturesDirty; 版本号统一 +1。越界命令(模板/实例数据
// 不应出现的不一致)防御性丢弃。
void LandPendingCommand(MaterialInstance& Instance, PendingParamCommand& Command) noexcept
{
    switch (Command.Kind) {
    case EPendingParamKind::Float:
        if (Command.ParamIndex >= Instance.Values.size()) {
            return;
        }
        Instance.Values[Command.ParamIndex][0] = Command.Value[0];  // 标量写 x
        Instance.Dirty = true;
        ++Instance.Version;
        break;
    case EPendingParamKind::Vec4: {
        if (Command.ParamIndex >= Instance.Values.size()) {
            return;
        }
        // Vec4 写前 4 分量(xyzw), 其余分量保持原值(与同步路径一致)。
        std::copy_n(Command.Value.begin(), 4, Instance.Values[Command.ParamIndex].begin());
        Instance.Dirty = true;
        ++Instance.Version;
        break;
    }
    case EPendingParamKind::Mat4:
        if (Command.ParamIndex >= Instance.Values.size()) {
            return;
        }
        Instance.Values[Command.ParamIndex] = Command.Value;  // 列主序 64B 整段
        Instance.Dirty = true;
        ++Instance.Version;
        break;
    case EPendingParamKind::Texture:
        if (Command.ParamIndex >= Instance.Textures.size()) {
            return;
        }
        Instance.Textures[Command.ParamIndex] = std::move(Command.Texture);  // nullptr = 清空
        Instance.TexturesDirty = true;
        ++Instance.Version;
        break;
    case EPendingParamKind::TextureName:
        if (Command.ParamIndex >= Instance.Textures.size()) {
            return;
        }
        // 惰性绑定: 槽位转名字解析(纹理对象由渲染线程 bind 时落地)。
        Instance.Textures[Command.ParamIndex].reset();
        if (Command.ParamIndex >= Instance.TextureNames.size()) {
            Instance.TextureNames.resize(Command.ParamIndex + 1);
        }
        Instance.TextureNames[Command.ParamIndex] = std::move(Command.Name);
        Instance.TexturesDirty = true;
        ++Instance.Version;
        break;
    }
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

    // 绑定类参数的布局覆盖检查(契约: 材质纹理槽须被材质集合布局
    // MaterialLayoutEntries 覆盖; H9/v2)。
    auto HasLayoutEntry = [Manifest](uint32_t Binding) {
        for (rhi::BindGroupLayoutEntry const& Entry : Manifest->MaterialLayoutEntries) {
            if (Entry.Binding == Binding) {
                return true;
            }
        }
        return false;
    };

    // 修复 C4: 值类参数打包直接采用清单反射偏移(ManifestParam::Offset), 声明序
    // 不再影响布局。混用不同 (Set,Binding) UBO 的参数时偏移会重叠 —— 实例 UBO
    // 是跨 UBO 的"值视图"(v1 已知语义), 打印一次性告警。
    uint32_t UniformSize = 0;
    uint32_t FirstUboSet = ~0u;
    uint32_t FirstUboBinding = ~0u;
    bool MixedUboWarned = false;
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
        if (shaders::isBindingParam(Param.Type)) {
            // 绑定类参数: 不进 UBO(记哨兵); 校验其位于材质集合(set = MaterialSet,
            // H9/v2)且绑定点被材质集合布局覆盖, 否则 Binder 无法写入。
            if (ManifestParam->Set != Manifest->MaterialSet) {
                std::fprintf(stderr,
                             "[MaterialLibrary] 模板 '%s': 纹理/绑定参数 '%s' 位于 set%u"
                             "(binding %u), 材质集合为 set%u, 该槽不会被写入\n",
                             Desc.Name.c_str(), Param.Name.c_str(),
                             ManifestParam->Set, ManifestParam->Binding, Manifest->MaterialSet);
            } else if (!HasLayoutEntry(ManifestParam->Binding)) {
                std::fprintf(stderr,
                             "[MaterialLibrary] 模板 '%s': 纹理/绑定参数 '%s' 的 binding %u"
                             "未被清单材质集合布局覆盖, 该槽不会被写入\n",
                             Desc.Name.c_str(), Param.Name.c_str(), ManifestParam->Binding);
            }
            Tmpl.ParamOffset.push_back(ParamOffsetInvalid);
            continue;
        }
        uint32_t const Size = packedSizeOf(Param.Type);
        if (Size == 0) {
            std::fprintf(stderr,
                         "[MaterialLibrary] 模板 '%s': 参数 '%s' 类型不可打包, 跳过\n",
                         Desc.Name.c_str(), Param.Name.c_str());
            Tmpl.ParamOffset.push_back(ParamOffsetInvalid);
            continue;
        }
        if (FirstUboSet == ~0u) {
            FirstUboSet     = ManifestParam->Set;
            FirstUboBinding = ManifestParam->Binding;
        } else if (!MixedUboWarned
                   && (ManifestParam->Set != FirstUboSet || ManifestParam->Binding != FirstUboBinding)) {
            // createTemplate 每模板仅调用一次, 打印一次即满足"一次性告警"。
            MixedUboWarned = true;
            std::fprintf(stderr,
                         "[MaterialLibrary] 模板 '%s': 值类参数混用多个 UBO"
                         "(set%u/b%u 与 set%u/b%u), 实例 UBO 为跨 UBO 值视图, "
                         "偏移可能重叠(v1 已知语义; H9 由 binder 按 (Set,Binding) 分流)\n",
                         Desc.Name.c_str(), FirstUboSet, FirstUboBinding,
                         ManifestParam->Set, ManifestParam->Binding);
        }
        Tmpl.ParamOffset.push_back(ManifestParam->Offset);
        UniformSize = std::max(UniformSize, ManifestParam->Offset + Size);
    }
    Tmpl.UniformSize = UniformSize;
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
    Inst.Textures.reserve(Tmpl->Desc.Params.size());
    Inst.TextureNames.reserve(Tmpl->Desc.Params.size());
    for (ParamDefault const& Param : Tmpl->Desc.Params) {
        Inst.Values.push_back(Param.Value);      // 复制值槽默认(64B 槽)
        Inst.Textures.push_back(Param.Texture);  // 复制纹理槽默认(可能 nullptr)
        Inst.TextureNames.emplace_back();        // 纹理名槽(惰性绑定; 空 = 无)
    }
    Inst.Dirty = true;
    // 待定参数通道(报告 §5.2 方案 A): 通道启用时装配期一次性创建队列,
    // 之后指针不可变(两线程只读); 未启用则保持同步落地路径(nullptr)。
    if (PendingChannelEnabled) {
        Inst.Pending = std::make_unique<PendingMaterialParams>();
    }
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
    // 模板参数表(Desc.Params)线性查找; 表即实例 Values/Textures 的索引空间。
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
        return false;                    // 参数在模板创建时被跳过(含全部绑定类参数)
    }
    // 修复 M4: 清单类型校验 —— 矩阵不接受标量分量写(单独写 m00 无矩阵语义),
    // 类型不符一次性告警并忽略写入。
    if (!CheckValueType(*Template, Index, "setFloat",
                        { shaders::EParamType::Float, shaders::EParamType::Int,
                          shaders::EParamType::UInt, shaders::EParamType::Bool,
                          shaders::EParamType::Vec2, shaders::EParamType::Vec3,
                          shaders::EParamType::Vec4 })) {
        return false;
    }
    if (Instance->Pending) {
        // 待定通道: 仅入队(游戏/逻辑线程), 渲染线程帧首 applyPending 落地。
        PendingParamCommand Command;
        Command.ParamIndex = Index;
        Command.Kind = EPendingParamKind::Float;
        Command.Value[0] = Value;        // 标量写 x 分量
        return Instance->Pending->tryEnqueue(Command);
    }
    Instance->Values[Index][0] = Value;  // 同步路径(通道未启用): 直接落地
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
    // 修复 M4: 清单类型校验 —— 标量(4B 有效)与矩阵不接受 16B 向量写;
    // 类型不符一次性告警并忽略写入。
    if (!CheckValueType(*Template, Index, "setVec4",
                        { shaders::EParamType::Vec2, shaders::EParamType::Vec3,
                          shaders::EParamType::Vec4 })) {
        return false;
    }
    if (Instance->Pending) {
        // 待定通道: 仅入队。
        PendingParamCommand Command;
        Command.ParamIndex = Index;
        Command.Kind = EPendingParamKind::Vec4;
        std::copy(Value.begin(), Value.end(), Command.Value.begin());
        return Instance->Pending->tryEnqueue(Command);
    }
    // Vec4 写前 4 分量(xyzw), 其余分量保持原值(Mat4 请用 setMat4)。
    std::copy(Value.begin(), Value.end(), Instance->Values[Index].begin());
    Instance->Dirty = true;
    ++Instance->Version;
    return true;
}

bool MaterialLibrary::setMat4(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                              std::array<float, 16> const& Value)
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
    // 修复 M4: 经清单校验 —— 仅 Mat4 参数接受 16 分量值槽(类型不符一次性告警)。
    if (!CheckValueType(*Template, Index, "setMat4", { shaders::EParamType::Mat4 })) {
        return false;
    }
    if (Instance->Pending) {
        // 待定通道: 仅入队(列主序 64B)。
        PendingParamCommand Command;
        Command.ParamIndex = Index;
        Command.Kind = EPendingParamKind::Mat4;
        Command.Value = Value;
        return Instance->Pending->tryEnqueue(Command);
    }
    Instance->Values[Index] = Value;     // 列主序 64B(4 列 × 16B), std140 直接拷贝
    Instance->Dirty = true;
    ++Instance->Version;
    return true;
}

bool MaterialLibrary::setMat4(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                              infra::Mat4f const& Value)
{
    // 行主序 infra::Mat4f → 列主序 16 分量
    // (与 render::SceneShaderLayout::storeMat4ColumnMajor 同约定)。
    std::array<float, 16> ColumnMajor{};
    for (int Col = 0; Col < 4; ++Col) {
        for (int Row = 0; Row < 4; ++Row) {
            ColumnMajor[static_cast<size_t>(Col) * 4 + static_cast<size_t>(Row)] = Value[Row][Col];
        }
    }
    return setMat4(InstanceHandle, Name, ColumnMajor);
}

bool MaterialLibrary::setTexture(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                                 std::shared_ptr<rhi::RTexture> Texture)
{
    uint32_t const Index = paramIndex(InstanceHandle, Name);
    if (Index == infra::HandleInvalidIndex) {
        return false;
    }
    MaterialInstance* Instance = Instances.get(InstanceHandle);
    MaterialTemplate* Template = Templates.get(Instance->Template);
    if (!Instance || !Template || Index >= Template->ParamOffset.size()) {
        return false;
    }
    if (!shaders::isTextureParam(Template->Desc.Params[Index].Type)) {
        return false;                    // 仅 Texture2D/TextureCube 参数接受纹理槽
    }
    if (Index >= Instance->Textures.size()) {
        return false;                    // 防御: 纹理槽与参数表对齐
    }
    if (Instance->Pending) {
        // 待定通道: 仅入队(纹理载荷所有权随队列槽位移交)。
        PendingParamCommand Command;
        Command.ParamIndex = Index;
        Command.Kind = EPendingParamKind::Texture;
        Command.Texture = std::move(Texture);
        return Instance->Pending->tryEnqueue(Command);
    }
    Instance->Textures[Index] = std::move(Texture);  // nullptr 允许: 清空槽位
    Instance->TexturesDirty = true;
    ++Instance->Version;
    return true;
}

std::shared_ptr<rhi::RTexture> MaterialLibrary::getTexture(MaterialInstanceHandle InstanceHandle,
                                                           std::string_view Name) const
{
    uint32_t const Index = paramIndex(InstanceHandle, Name);
    if (Index == infra::HandleInvalidIndex) {
        return nullptr;
    }
    MaterialInstance const* Instance = Instances.get(InstanceHandle);
    MaterialTemplate const* Template = Templates.get(Instance->Template);
    if (!Instance || !Template || Index >= Instance->Textures.size()
        || !shaders::isTextureParam(Template->Desc.Params[Index].Type)) {
        return nullptr;
    }
    return Instance->Textures[Index];
}

bool MaterialLibrary::setTextureName(MaterialInstanceHandle InstanceHandle,
                                     std::string_view Name, std::string TextureName)
{
    uint32_t const Index = paramIndex(InstanceHandle, Name);
    if (Index == infra::HandleInvalidIndex) {
        return false;
    }
    MaterialInstance* Instance = Instances.get(InstanceHandle);
    MaterialTemplate* Template = Templates.get(Instance->Template);
    if (!Instance || !Template || Index >= Template->ParamOffset.size()) {
        return false;
    }
    if (!shaders::isTextureParam(Template->Desc.Params[Index].Type)) {
        return false;                    // 仅 Texture2D/TextureCube 参数接受纹理名
    }
    if (Instance->Pending) {
        // 待定通道: 仅入队(纹理名载荷所有权随队列槽位移交)。
        PendingParamCommand Command;
        Command.ParamIndex = Index;
        Command.Kind = EPendingParamKind::TextureName;
        Command.Name = std::move(TextureName);
        return Instance->Pending->tryEnqueue(Command);
    }
    // 同步落地(离线/单线程路径): 槽位转名字解析, 纹理对象由 binder 落地。
    if (Index >= Instance->Textures.size()) {
        return false;
    }
    Instance->Textures[Index].reset();
    if (Index >= Instance->TextureNames.size()) {
        Instance->TextureNames.resize(Index + 1);
    }
    Instance->TextureNames[Index] = std::move(TextureName);
    Instance->TexturesDirty = true;
    ++Instance->Version;
    return true;
}

void MaterialLibrary::enablePendingChannel() noexcept
{
    // 装配期单线程调用(先于 createInstance); 之后开关跨线程只读。
    PendingChannelEnabled = true;
}

size_t MaterialLibrary::applyPending() noexcept
{
    size_t Landed = 0;
    // 遍历全部存活实例(池稳态只读, 见文件头线程安全论证第 3 条)。
    Instances.doForEachAlive([&](MaterialInstance& Instance) {
        if (!Instance.Pending) {
            return;                      // 通道未启用: set* 走同步路径, 无积压
        }
        // 排空队列: 单消费者 FIFO, 同一实例同一参数多条命令按序应用、末条生效;
        // 与游戏线程并发入队安全(MPMCQueue 槽位序号协议, 无撕裂)。
        while (std::optional<PendingParamCommand> Command = Instance.Pending->tryDequeue()) {
            LandPendingCommand(Instance, *Command);
            ++Landed;
        }
    });
    return Landed;
}

void MaterialLibrary::clear() noexcept
{
    // 清空模板与实例池(实例待定队列随实例销毁, GPU 侧缓存由
    // MaterialBinder::invalidateDeviceResources 负责)。
    Templates.clear();
    Instances.clear();
}

} // namespace pictor::mirfak::material
