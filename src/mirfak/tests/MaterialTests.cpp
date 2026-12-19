// ============================================================================
// MaterialTests.cpp — 材质子系统 CPU 单测(零 GPU 依赖)
// ============================================================================
//
// 覆盖:
//   1. packedSizeOf / packedAlignOf 打包规则
//   2. createTemplate("scene_unlit") 成功、UniformSize==128、偏移单调且对齐;
//      未知着色器名 → 无效句柄
//   3. createInstance 默认值复制; setFloat 写 x / Dirty / Version; setVec4 全分量
//   4. setFloat 未知参数名 → false 且值不变
//   5. 模板打包偏移与清单参数偏移一致(scene_unlit 5 参数逐一断言)
//   6. HandlePool 生命周期: create/get/destroy、槽位复用 Epoch 递增、旧句柄失效

#include "TestFramework.h"

#include <mirfak/core/Handle.hpp>
#include <mirfak/material/Material.hpp>
#include <mirfak/shaders/ShaderManifest.hpp>

#include <array>
#include <cstdint>
#include <string>

using namespace pictor::mirfak;
using namespace pictor::mirfak::material;
using namespace pictor::mirfak::shaders;

namespace {

// 声明全部 5 个 scene_unlit 参数(与清单顺序一致)的模板描述。
MaterialTemplateDesc MakeSceneUnlitDesc(std::string Name)
{
    MaterialTemplateDesc Desc;
    Desc.Name   = std::move(Name);
    Desc.Shader = "scene_unlit";
    Desc.Params = {
        { "ViewProj",   EParamType::Mat4 },
        { "CameraPos",  EParamType::Vec4 },
        { "LightDir",   EParamType::Vec4 },
        { "LightColor", EParamType::Vec4 },
        { "Ambient",    EParamType::Vec4 },
    };
    return Desc;
}

} // namespace

// ---- 1. 打包规则: 大小/对齐与规范一致 ----
PICTOR_TEST_CASE(Material_PackedSizeAlignRules)
{
    // 标量: (4, 4)
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Float), 4u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Float), 4u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Int), 4u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Int), 4u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::UInt), 4u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::UInt), 4u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Bool), 4u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Bool), 4u);
    // 向量/矩阵
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Vec2), 8u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Vec2), 8u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Vec3), 12u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Vec3), 16u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Vec4), 16u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Vec4), 16u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Mat4), 64u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Mat4), 16u);
    // 绑定类参数不参与 UBO 打包: (0, 0)
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Texture2D), 0u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Texture2D), 0u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::TextureCube), 0u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::TextureCube), 0u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::Sampler), 0u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::Sampler), 0u);
    PICTOR_CHECK_EQ(packedSizeOf(EParamType::StorageBuffer), 0u);
    PICTOR_CHECK_EQ(packedAlignOf(EParamType::StorageBuffer), 0u);
}

// ---- 2. 模板创建: 打包布局 + 未知着色器拒绝 ----
PICTOR_TEST_CASE(Material_CreateTemplateSceneUnlit)
{
    MaterialLibrary Library;
    MaterialTemplateDesc Desc = MakeSceneUnlitDesc("TestSceneUnlit");

    MaterialTemplateHandle Handle = Library.createTemplate(Desc);
    PICTOR_CHECK(Handle.isValid());
    MaterialTemplate const* Tmpl = Library.get(Handle);
    PICTOR_CHECK(Tmpl != nullptr);
    if (!Tmpl) {
        return;
    }

    // 128 = 64(ViewProj) + 16×4(其余 4 个 Vec4)
    PICTOR_CHECK_EQ(Tmpl->UniformSize, 128u);
    PICTOR_CHECK_EQ(Tmpl->ParamOffset.size(), Desc.Params.size());
    PICTOR_CHECK_EQ(Tmpl->ParamOffset.size(), 5u);
    PICTOR_CHECK(Tmpl->Manifest != nullptr);

    // 偏移单调递增且按类型对齐
    for (size_t I = 0; I < Tmpl->ParamOffset.size(); ++I) {
        PICTOR_CHECK_EQ(Tmpl->ParamOffset[I] % packedAlignOf(Desc.Params[I].Type), 0u);
        if (I > 0) {
            PICTOR_CHECK_GT(Tmpl->ParamOffset[I], Tmpl->ParamOffset[I - 1]);
        }
    }

    // 未知着色器名 → 无效句柄(stderr 提示由实现负责)
    MaterialTemplateDesc BadDesc;
    BadDesc.Name   = "BadTemplate";
    BadDesc.Shader = "definitely_not_a_builtin_shader";
    MaterialTemplateHandle BadHandle = Library.createTemplate(BadDesc);
    PICTOR_CHECK(!BadHandle.isValid());
    PICTOR_CHECK(Library.get(BadHandle) == nullptr);
}

// ---- 3. 实例: 默认值复制 + setFloat/setVec4 写入 ----
PICTOR_TEST_CASE(Material_InstanceDefaultsAndSetters)
{
    MaterialLibrary Library;
    MaterialTemplateDesc Desc = MakeSceneUnlitDesc("Setters");
    // 带默认值(Mat4 默认值 v1 不参与绑定, 但实例值槽仍按默认复制)
    Desc.Params[0].Value = { 1.f, 2.f, 3.f, 4.f };
    Desc.Params[3].Value = { 1.f, 1.f, 1.f, 1.f };
    Desc.Params[4].Value = { 0.2f, 0.2f, 0.2f, 1.f };

    MaterialTemplateHandle TemplateHandle = Library.createTemplate(Desc);
    PICTOR_CHECK(TemplateHandle.isValid());
    MaterialInstanceHandle InstanceHandle = Library.createInstance(TemplateHandle);
    PICTOR_CHECK(InstanceHandle.isValid());

    MaterialInstance const* Inst = Library.get(InstanceHandle);
    PICTOR_CHECK(Inst != nullptr);
    if (!Inst) {
        return;
    }
    PICTOR_CHECK(Inst->Dirty);
    PICTOR_CHECK_EQ(Inst->Values.size(), 5u);
    // 默认值 = 模板默认
    PICTOR_CHECK_NEAR(Inst->Values[0][0], 1.f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[0][1], 2.f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[0][2], 3.f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[0][3], 4.f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[3][0], 1.f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[4][2], 0.2f, 1e-6f);

    // setFloat: 写 x 分量, Dirty=true, Version 递增, 其余分量不变
    uint64_t const Version0 = Inst->Version;
    PICTOR_CHECK(Library.setFloat(InstanceHandle, "LightColor", 0.5f));
    PICTOR_CHECK(Inst->Dirty);
    PICTOR_CHECK_EQ(Inst->Version, Version0 + 1);
    PICTOR_CHECK_NEAR(Inst->Values[3][0], 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[3][1], 1.f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[3][2], 1.f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[3][3], 1.f, 1e-6f);

    // setVec4: 全分量写入, Version 再次递增
    std::array<float, 4> const NewColor{ 0.25f, 0.5f, 0.75f, 1.f };
    uint64_t const Version1 = Inst->Version;
    PICTOR_CHECK(Library.setVec4(InstanceHandle, "LightColor", NewColor));
    PICTOR_CHECK_EQ(Inst->Version, Version1 + 1);
    PICTOR_CHECK_NEAR(Inst->Values[3][0], 0.25f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[3][1], 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[3][2], 0.75f, 1e-6f);
    PICTOR_CHECK_NEAR(Inst->Values[3][3], 1.f, 1e-6f);
}

// ---- 4. 未知参数名: 写入失败且状态不变 ----
PICTOR_TEST_CASE(Material_SetUnknownParamFails)
{
    MaterialLibrary Library;
    MaterialTemplateDesc Desc;
    Desc.Name   = "UnknownParam";
    Desc.Shader = "scene_unlit";
    Desc.Params = {
        { "LightColor", EParamType::Vec4, { 1.f, 1.f, 1.f, 1.f } },
    };
    MaterialTemplateHandle TemplateHandle = Library.createTemplate(Desc);
    PICTOR_CHECK(TemplateHandle.isValid());
    MaterialInstanceHandle InstanceHandle = Library.createInstance(TemplateHandle);
    MaterialInstance const* Inst = Library.get(InstanceHandle);
    PICTOR_CHECK(Inst != nullptr);
    if (!Inst) {
        return;
    }

    float const ValueBefore  = Inst->Values[0][0];
    uint64_t const VersionBefore = Inst->Version;
    bool const DirtyBefore   = Inst->Dirty;

    PICTOR_CHECK(!Library.setFloat(InstanceHandle, "NoSuchParam", 9.f));
    PICTOR_CHECK_NEAR(Inst->Values[0][0], ValueBefore, 1e-6f);
    PICTOR_CHECK_EQ(Inst->Version, VersionBefore);
    PICTOR_CHECK_EQ(Inst->Dirty, DirtyBefore);
}

// ---- 5. 模板打包偏移与清单参数偏移一致 ----
PICTOR_TEST_CASE(Material_ParamPackingMatchesManifest)
{
    MaterialLibrary Library;
    MaterialTemplateDesc Desc = MakeSceneUnlitDesc("PackCheck");
    MaterialTemplateHandle Handle = Library.createTemplate(Desc);
    PICTOR_CHECK(Handle.isValid());

    ShaderManifest const* Manifest = findBuiltinManifest(Desc.Shader);
    PICTOR_CHECK(Manifest != nullptr);
    MaterialTemplate const* Tmpl = Library.get(Handle);
    PICTOR_CHECK(Tmpl != nullptr);
    if (!Manifest || !Tmpl) {
        return;
    }

    // 清单查找 API 基本行为
    ManifestParam const* AmbientParam = Manifest->findParam("Ambient");
    PICTOR_CHECK(AmbientParam != nullptr);
    if (AmbientParam) {
        PICTOR_CHECK_EQ(AmbientParam->Offset, 112u);
    }
    PICTOR_CHECK(Manifest->findParam("NoSuchParam") == nullptr);
    PICTOR_CHECK_EQ(Manifest->Params.size(), 5u);
    PICTOR_CHECK_EQ(Manifest->PushConstantSize, 80u);

    // 逐参数断言: 模板打包偏移 == 清单偏移(按声明序, 且参数名一致)
    PICTOR_CHECK_EQ(Tmpl->ParamOffset.size(), Manifest->Params.size());
    size_t const Count = Tmpl->ParamOffset.size() < Manifest->Params.size()
                             ? Tmpl->ParamOffset.size()
                             : Manifest->Params.size();
    for (size_t I = 0; I < Count; ++I) {
        PICTOR_CHECK_EQ(Tmpl->Desc.Params[I].Name, Manifest->Params[I].Name);
        PICTOR_CHECK_EQ(Tmpl->ParamOffset[I], Manifest->Params[I].Offset);
        PICTOR_CHECK_EQ(Tmpl->ParamOffset[I] % packedAlignOf(Tmpl->Desc.Params[I].Type), 0u);
    }
    // ui_rect / blit 清单存在性(注册表完整性抽查)
    PICTOR_CHECK(findBuiltinManifest("ui_rect") != nullptr);
    PICTOR_CHECK(findBuiltinManifest("blit") != nullptr);
    PICTOR_CHECK(findBuiltinManifest("not_a_shader") == nullptr);
}

// ---- 6. HandlePool: 生命周期 / 槽位复用世代 / 旧句柄失效 ----
PICTOR_TEST_CASE(Material_HandlePoolLifecycle)
{
    HandlePool<int, int> Pool;

    Handle<int> H1 = Pool.create(42);
    PICTOR_CHECK(H1.isValid());
    PICTOR_CHECK(Pool.isAlive(H1));
    PICTOR_CHECK(Pool.get(H1) != nullptr);
    PICTOR_CHECK_EQ(*Pool.get(H1), 42);
    PICTOR_CHECK_EQ(Pool.size(), 1u);

    // destroy 后立即失效
    Pool.destroy(H1);
    PICTOR_CHECK(!Pool.isAlive(H1));
    PICTOR_CHECK(Pool.get(H1) == nullptr);
    PICTOR_CHECK_EQ(Pool.size(), 0u);

    // 槽位复用: Epoch 递增, 旧句柄失效, 新句柄可用
    Handle<int> H2 = Pool.create(7);
    PICTOR_CHECK_EQ(H2.Index, H1.Index);
    PICTOR_CHECK_GT(H2.Epoch, H1.Epoch);
    PICTOR_CHECK(Pool.isAlive(H2));
    PICTOR_CHECK(!Pool.isAlive(H1));
    PICTOR_CHECK_EQ(*Pool.get(H2), 7);

    // 对已失效句柄重复 destroy 无副作用(不影响存活句柄)
    Pool.destroy(H1);
    PICTOR_CHECK(Pool.isAlive(H2));
    PICTOR_CHECK_EQ(*Pool.get(H2), 7);
    PICTOR_CHECK_EQ(Pool.size(), 1u);

    // clear: 全部失效且世代推进
    Pool.clear();
    PICTOR_CHECK(!Pool.isAlive(H2));
    PICTOR_CHECK_EQ(Pool.size(), 0u);
}
