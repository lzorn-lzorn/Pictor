#pragma once
// ============================================================================
// MaterialBinder.hpp — 材质运行时绑定(UBO 打包 + BindGroup)
// ============================================================================
//
// bind() 保证实例的 uniform 段与 RBindGroup 就绪:
//   * 脏实例(值槽) → 按模板清单布局把参数值写进实例私有 UBO(CPUToGPU 持久映射);
//   * 纹理槽变化 → 重建绑定组: 实例 UBO + 材质纹理的组合图像采样器条目
//     (P1 仅管理 set0; 绑定点取清单 ManifestParam.Set/Binding);
//   * 布局/绑定组按 (模板清单, 实例) 缓存, 参数不变时零重建;
//   * 设备失效 → invalidateDeviceResources() 清空 GPU 侧缓存, CPU 值保留。
//
// H9 契约(修复: 实例 UBO 不得顶替 Frame UBO 槽):
//   实例 UBO 只允许绑定到着色器的材质专用 UBO 槽(清单 MaterialUboBinding,
//   ShaderReflect 按 UBO 变量名约定反射; 无 = ~0u)。scene_unlit/scene_line
//   当前没有材质 UBO(其 LayoutEntries 的 UniformBuffer 条目是 Frame/Lights
//   场景常量) —— bind() 检测到缺失即打印一次性告警并返回 nullptr, 绝不把
//   实例 UBO 写入 Frame 槽(布局冲突/帧数据被覆盖)。待 scene_unlit 增加专用
//   材质 UBO 绑定(H9 里程碑)后, 生成文件重建即自动启用绑定。

#include <infra/rhi/Rhi.hpp>

#include <memory>

#include <infra/functions/Handle.hpp>
#include <mirfak/material/Material.hpp>

namespace pictor::mirfak {

class TextureRegistry;

namespace material {

class MaterialBinder
{
public:
    explicit MaterialBinder(rhi::RDevice& Device);
    ~MaterialBinder();

    MaterialBinder(MaterialBinder const&) = delete;
    MaterialBinder& operator=(MaterialBinder const&) = delete;

    /**
     * @brief 确保实例 uniform/bind group 就绪并返回其 bind group。
     * @param Textures 场景纹理注册表(可空): 名字绑定的纹理槽(TextureNames
     *        非空而 Textures 空)在此按名解析落地 —— 纹理创建由渲染线程帧首
     *        drain 完成, 首次 bind 前名字必已就绪(注册表 find 返回 nullptr
     *        时跳过该槽, 下一帧重试)。
     * @return 绑定组; 设备创建失败返回 nullptr。H9 契约: 清单无材质专用
     *         UBO(MaterialUboBinding == ~0u)时一次性告警并返回 nullptr ——
     *         实例 UBO 不会被顶替绑定到 Frame/Lights 场景 UBO 槽。
     */
    [[nodiscard]] std::shared_ptr<rhi::RBindGroup> bind(MaterialLibrary& Library,
                                                        MaterialInstanceHandle InstanceHandle,
                                                        TextureRegistry* Textures = nullptr);

    /**
     * @brief 按模板清单取(或创建)绑定布局 —— 内容 = 清单 set0 布局(含场景
     *        Frame/Lights 等条目, 与着色器反射一致; 材质绑定是否可用见
     *        bind() 的 H9 契约)。
     */
    [[nodiscard]] std::shared_ptr<rhi::RBindGroupLayout> layout(MaterialLibrary& Library,
                                                                MaterialTemplateHandle TemplateHandle);

    /** @brief 设备失效: 清空全部布局/绑定组/UBO 缓存。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
    rhi::RDevice* Device{nullptr};
};

} // namespace material

} // namespace pictor::mirfak
