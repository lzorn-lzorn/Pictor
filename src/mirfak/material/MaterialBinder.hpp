#pragma once
// ============================================================================
// MaterialBinder.hpp — 材质运行时绑定(UBO 打包 + BindGroup)
// ============================================================================
//
// bind() 保证实例的 uniform 段与 RBindGroup 就绪:
//   * 脏实例(值槽) → 按模板清单布局把参数值写进实例私有 UBO(CPUToGPU 持久映射);
//   * 纹理槽变化 → 重建绑定组: 实例 UBO + 材质纹理的组合图像采样器条目
//     (P1 仅管理 set0; 绑定点取清单 UniformBuffer 条目与 ManifestParam.Set/Binding);
//   * 布局/绑定组按 (模板清单, 实例) 缓存, 参数不变时零重建;
//   * 设备失效 → invalidateDeviceResources() 清空 GPU 侧缓存, CPU 值保留。

#include <infra/rhi/Rhi.hpp>

#include <memory>

#include <infra/functions/Handle.hpp>
#include <mirfak/material/Material.hpp>

namespace pictor::mirfak::material {

class MaterialBinder
{
public:
    explicit MaterialBinder(rhi::RDevice& Device);
    ~MaterialBinder();

    MaterialBinder(MaterialBinder const&) = delete;
    MaterialBinder& operator=(MaterialBinder const&) = delete;

    /**
     * @brief 确保实例 uniform/bind group 就绪并返回其 bind group。
     * @return 绑定组; 设备创建失败返回 nullptr。
     */
    [[nodiscard]] std::shared_ptr<rhi::RBindGroup> bind(MaterialLibrary& Library,
                                                        MaterialInstanceHandle InstanceHandle);

    /** @brief 按模板清单取(或创建)绑定布局(set0 = 实例 UBO + 材质级纹理槽)。 */
    [[nodiscard]] std::shared_ptr<rhi::RBindGroupLayout> layout(MaterialLibrary& Library,
                                                                MaterialTemplateHandle TemplateHandle);

    /** @brief 设备失效: 清空全部布局/绑定组/UBO 缓存。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
    rhi::RDevice* Device{nullptr};
};

} // namespace pictor::mirfak::material
