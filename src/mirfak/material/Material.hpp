#pragma once
// ============================================================================
// Material.hpp — 材质系统: 模板 / 实例 / 参数打包
// ============================================================================
//
// 四层结构(设计提案第 4 节):
//   Shader + ShaderManifest   —— 着色器与参数模式(见 shaders/)
//   MaterialTemplate          —— 模板: 着色器 + 域 + 参数默认值
//   MaterialInstance          —— 实例: 只存与默认不同的参数, 脏标记驱动重打包
//   MaterialBinder            —— 运行时绑定: UBO 打包 + RBindGroup(见下)
//
// v1 范围: uniform 标量/向量参数(set0 UBO 打包); 纹理参数由各 Pass 直接
// 绑定(UI 白图/图集), 材质级纹理槽为后续里程碑。

#include <infra/rhi/Rhi.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>
#include <mirfak/shaders/ShaderManifest.hpp>

namespace pictor::mirfak::material {

enum class EMaterialDomain : uint8_t
{
    Surface,     // BasePass 参与光照
    PostProcess, // 后处理链
    UI,          // UI Pass
    Particle,    // 粒子 Pass
    Volume,      // 体积雾等
    Debug,       // 调试绘制
};

struct MaterialTemplateTag {};
struct MaterialInstanceTag {};
using MaterialTemplateHandle = infra::Handle<MaterialTemplateTag>;
using MaterialInstanceHandle = infra::Handle<MaterialInstanceTag>;

/** @brief 模板参数默认值(向量化的值槽; 标量取 x)。 */
struct ParamDefault
{
    std::string Name;
    shaders::EParamType Type{shaders::EParamType::Float};
    std::array<float, 4> Value{};
};

struct MaterialTemplateDesc
{
    std::string Name;
    std::string Shader;                    // 内建着色器名(如 "scene_unlit")
    EMaterialDomain Domain{EMaterialDomain::Surface};
    std::vector<ParamDefault> Params;
};

/** @brief 模板运行时数据(渲染线程访问; 池内存储)。 */
struct MaterialTemplate
{
    MaterialTemplateDesc Desc;
    shaders::ShaderManifest const* Manifest{nullptr};
    uint32_t UniformSize{0};               // 打包后 uniform 段字节数
    std::vector<uint32_t> ParamOffset;     // 与 Desc.Params 对齐的打包偏移
};

/** @brief 实例运行时数据(渲染线程访问)。 */
struct MaterialInstance
{
    MaterialTemplateHandle Template;
    std::vector<std::array<float, 4>> Values;   // 当前值(创建时复制默认)
    bool Dirty{true};
    uint64_t Version{0};

    // GPU 侧缓存(仅渲染线程, MaterialBinder 填充)
    std::shared_ptr<rhi::RBuffer> UniformBuffer;
    std::shared_ptr<rhi::RBindGroup> BindGroup;
    uint64_t BindGeneration{0};     // 与 MaterialBinder 世代对齐(设备失效检测)
};

class MaterialLibrary
{
public:
    /** @brief 创建模板: 按清单校验参数并计算打包布局。 */
    [[nodiscard]] MaterialTemplateHandle createTemplate(MaterialTemplateDesc const& Desc);

    /** @brief 由模板创建实例(参数取默认值)。 */
    [[nodiscard]] MaterialInstanceHandle createInstance(MaterialTemplateHandle Template);

    [[nodiscard]] MaterialTemplate* get(MaterialTemplateHandle TemplateHandle) noexcept;
    [[nodiscard]] MaterialTemplate const* get(MaterialTemplateHandle TemplateHandle) const noexcept;
    [[nodiscard]] MaterialInstance* get(MaterialInstanceHandle InstanceHandle) noexcept;
    [[nodiscard]] MaterialInstance const* get(MaterialInstanceHandle InstanceHandle) const noexcept;

    // ---- 实例参数写入(按名字 → 模板参数表解析; 成功返回 true) ----
    bool setFloat(MaterialInstanceHandle InstanceHandle, std::string_view Name, float Value);
    bool setVec4(MaterialInstanceHandle InstanceHandle, std::string_view Name, std::array<float, 4> const& Value);

    /** @brief 清空全部模板/实例(设备失效路径; GPU 缓存见 MaterialBinder)。 */
    void clear() noexcept;

    [[nodiscard]] size_t templateCount() const noexcept { return Templates.size(); }
    [[nodiscard]] size_t instanceCount() const noexcept { return Instances.size(); }

private:
    [[nodiscard]] uint32_t paramIndex(MaterialInstanceHandle InstanceHandle, std::string_view Name) const;

    infra::HandlePool<MaterialTemplateTag, MaterialTemplate> Templates;
    infra::HandlePool<MaterialInstanceTag, MaterialInstance> Instances;
};

/** @brief 按类型打包对齐与大小(清单顺序即布局; 与 MaterialLibrary 共用)。 */
[[nodiscard]] uint32_t packedSizeOf(shaders::EParamType Type) noexcept;
[[nodiscard]] uint32_t packedAlignOf(shaders::EParamType Type) noexcept;

} // namespace pictor::mirfak::material
