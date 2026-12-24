// ============================================================================
// MaterialPackingTests.cpp — W5 材质打包布局与待定参数通道单测(纯 CPU)
// ============================================================================
//
// 覆盖(任务书 W5 完成标准):
//   打包表(packedSizeOf/packedAlignOf)与 std140 契约;
//   createTemplate 采用清单反射偏移(C4): ParamOffset == ManifestParam::Offset,
//   声明序不影响布局, UniformSize = max(offset + size);
//   清单偏移与 render::SceneShaderLayout 的 std140 期望一致;
//   混用多 UBO 参数的模板偏移重叠语义(v1 跨 UBO 值视图);
//   set* 的清单类型校验(M4): 类型不符一次性告警 + 拒绝写入;
//   setMat4 列主序值槽与行主序 Mat4f 重载的转置;
//   待定队列(报告 §5.2 方案 A): 入队未 apply 不生效 / applyPending 落地标
//   Dirty / 同参数多条命令末条生效 / 混流按序落地 / setTexture 入队落地 /
//   队满丢新命令 / 通道只影响启用后创建的实例;
//   同步路径(通道未启用)行为不变; applyPending 空队列 no-op。
// 无 GPU/Vulkan 运行期依赖: 仅依赖内置清单数据(scene_unlit 的 SceneFrame
// 稳定成员, 与 render::SceneShaderLayout 契约同源)与 MaterialLibrary 的
// CPU 侧逻辑。
//
// 注: 含 "AlbedoMap" 纹理参数的模板因当前内置清单无纹理类参数, createTemplate
// 会打印一条"未通过清单校验"警告并记打包哨兵 —— 与 v1 行为一致, 实例纹理槽
// 仍可经 setTexture 使用(见 PendingSetTextureEnqueuedAndLanded)。

#include "TestHarness.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <infra/math/Matrix.hpp>
#include <mirfak/material/Material.hpp>
#include <mirfak/render/SceneShaderLayout.hpp>   // C4: 校验清单偏移与 std140 期望一致
#include <mirfak/shaders/ShaderManifest.hpp>

using namespace pictor::mirfak;
using namespace pictor::mirfak::material;
using namespace pictor::mirfak::shaders;
using namespace pictor::rhi;

namespace {

// scene_unlit 清单中用于打包校验的 SceneFrame 稳定成员
// (与 render::SceneShaderLayout.hpp 的 ScenePerFrameUniforms 契约同源)。
namespace ParamNames {
inline constexpr std::string_view Mat4Param   = "ViewProj";
inline constexpr std::string_view Vec4ParamA  = "Ambient";
inline constexpr std::string_view Vec4ParamB  = "FrameParams";
inline constexpr std::string_view TextureParam = "AlbedoMap";
} // namespace ParamNames

// 值类参数模板(全部可通过 scene_unlit 清单校验): Mat4 + 2×Vec4。
[[nodiscard]] MaterialTemplateDesc makeTemplateDesc()
{
    MaterialTemplateDesc Desc;
    Desc.Name   = "PackingTest";
    Desc.Shader = std::string(SceneUnlitShader);
    Desc.Params = {
        ParamDefault{ std::string(ParamNames::Mat4Param), EParamType::Mat4, {}, {} },
        ParamDefault{ std::string(ParamNames::Vec4ParamA), EParamType::Vec4, {}, {} },
        ParamDefault{ std::string(ParamNames::Vec4ParamB), EParamType::Vec4, {}, {} },
    };
    return Desc;
}

// 附纹理参数的模板(纹理参数不在清单中 → 打包哨兵, 纹理槽仍可用)。
[[nodiscard]] MaterialTemplateDesc makeTextureTemplateDesc()
{
    MaterialTemplateDesc Desc = makeTemplateDesc();
    Desc.Name = "TextureSlotTest";
    Desc.Params.push_back(
        ParamDefault{ std::string(ParamNames::TextureParam), EParamType::Texture2D, {}, {} });
    return Desc;
}

// 按名字取模板参数索引(与 MaterialLibrary::paramIndex 同一索引空间)。
[[nodiscard]] uint32_t findParamIndex(MaterialLibrary& Library,
                                      MaterialTemplateHandle Template,
                                      std::string_view Name)
{
    MaterialTemplate const* T = Library.get(Template);
    if (!T) {
        return infra::HandleInvalidIndex;
    }
    for (uint32_t I = 0; I < T->Desc.Params.size(); ++I) {
        if (T->Desc.Params[I].Name == Name) {
            return I;
        }
    }
    return infra::HandleInvalidIndex;
}

// ----------------------------------------------------------------------------
// 非空纹理载荷的身份令牌
// ----------------------------------------------------------------------------
// 无设备环境无法创建真实 RTexture: 用 shared_ptr 别名构造 —— 控制块持有真实
// 对象(引用计数语义有效), 指针指向对齐存储仅作身份比较, 队列/落地/读回
// 路径均不解引用该指针。
struct TextureTokenOwner {};

[[nodiscard]] std::shared_ptr<pictor::rhi::RTexture> makeTextureToken()
{
    alignas(16) static std::byte DummyTextureStorage[64];
    return std::shared_ptr<pictor::rhi::RTexture>(
        std::make_shared<TextureTokenOwner>(),
        reinterpret_cast<pictor::rhi::RTexture*>(DummyTextureStorage));
}

} // namespace

// ============================================================================
// 1) 打包表与 std140 布局
// ============================================================================

TEST_CASE(PackedTableMatchesStd140)
{
    // 值类: (size, align) 按 std140 —— 标量 4/4, Vec2 8/8, Vec3 12/16,
    // Vec4 16/16, Mat4 64/16(4 列 × 16B 对齐); 绑定类不进 UBO → 0/0。
    CHECK_EQ(packedSizeOf(EParamType::Float), 4u);
    CHECK_EQ(packedAlignOf(EParamType::Float), 4u);
    CHECK_EQ(packedSizeOf(EParamType::Vec2), 8u);
    CHECK_EQ(packedAlignOf(EParamType::Vec2), 8u);
    CHECK_EQ(packedSizeOf(EParamType::Vec3), 12u);
    CHECK_EQ(packedAlignOf(EParamType::Vec3), 16u);
    CHECK_EQ(packedSizeOf(EParamType::Vec4), 16u);
    CHECK_EQ(packedAlignOf(EParamType::Vec4), 16u);
    CHECK_EQ(packedSizeOf(EParamType::Mat4), 64u);
    CHECK_EQ(packedAlignOf(EParamType::Mat4), 16u);
    // 整型/布尔与标量同布局。
    CHECK_EQ(packedSizeOf(EParamType::Int), 4u);
    CHECK_EQ(packedSizeOf(EParamType::UInt), 4u);
    CHECK_EQ(packedSizeOf(EParamType::Bool), 4u);
    // 绑定类参数不参与 UBO 打包。
    for (EParamType Type : { EParamType::Texture2D, EParamType::TextureCube,
                             EParamType::Sampler, EParamType::StorageBuffer }) {
        CHECK_EQ(packedSizeOf(Type), 0u);
        CHECK_EQ(packedAlignOf(Type), 0u);
    }
}

TEST_CASE(Mat4Std140LayoutViaCreateTemplate)
{
    // 前置: scene_unlit 清单含 SceneFrame 稳定成员(与 SceneShaderLayout 契约同源)。
    ShaderManifest const* Manifest = findBuiltinManifest(SceneUnlitShader);
    REQUIRE(Manifest != nullptr);
    ManifestParam const* ViewProj = Manifest->findParam(ParamNames::Mat4Param);
    REQUIRE(ViewProj != nullptr);
    CHECK(ViewProj->Type == EParamType::Mat4);

    MaterialLibrary Library;
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    REQUIRE(Template.isValid());

    MaterialTemplate const* T = Library.get(Template);
    REQUIRE(T != nullptr);
    REQUIRE(T->ParamOffset.size() == 3u);

    uint32_t const Mat4Idx    = findParamIndex(Library, Template, ParamNames::Mat4Param);
    uint32_t const AmbientIdx = findParamIndex(Library, Template, ParamNames::Vec4ParamA);
    uint32_t const FrameIdx   = findParamIndex(Library, Template, ParamNames::Vec4ParamB);
    REQUIRE(Mat4Idx != infra::HandleInvalidIndex);
    REQUIRE(AmbientIdx != infra::HandleInvalidIndex);
    REQUIRE(FrameIdx != infra::HandleInvalidIndex);

    // 修复 C4: 打包直接采用清单反射偏移(SPIR-V Offset 真值), 声明序不影响
    // 布局: ViewProj@0(64B, end 64)、FrameParams@160(16B, end 176)、
    // Ambient@176(16B, end 192) —— 模板声明序 {ViewProj, Ambient, FrameParams}
    // 与清单成员序不同, ParamOffset 仍取各自清单偏移。
    CHECK_EQ(T->ParamOffset[Mat4Idx], 0u);       // ViewProj@0
    CHECK_EQ(T->ParamOffset[AmbientIdx], 176u);  // Ambient@176
    CHECK_EQ(T->ParamOffset[FrameIdx], 160u);    // FrameParams@160
    CHECK_EQ(T->UniformSize, 192u);              // max(end) = 192

    // 实例值槽/纹理槽与参数表对齐, 每参数一个 64B 值槽。
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    REQUIRE(Instance.isValid());
    MaterialInstance const* I = Library.get(Instance);
    REQUIRE(I != nullptr);
    CHECK_EQ(I->Values.size(), 3u);
    CHECK_EQ(I->Textures.size(), 3u);
}

TEST_CASE(ManifestOffsetsIndependentOfDeclarationOrder)
{
    // 修复 C4 新增: 模板参数声明序倒置(Ambient, FrameParams, ViewProj)→ 偏移
    // 仍取清单真值, 不随声明序重排。
    MaterialTemplateDesc Desc;
    Desc.Name   = "PackingReversed";
    Desc.Shader = std::string(SceneUnlitShader);
    Desc.Params = {
        ParamDefault{ std::string(ParamNames::Vec4ParamA), EParamType::Vec4, {}, {} },
        ParamDefault{ std::string(ParamNames::Vec4ParamB), EParamType::Vec4, {}, {} },
        ParamDefault{ std::string(ParamNames::Mat4Param), EParamType::Mat4, {}, {} },
    };
    MaterialLibrary Library;
    MaterialTemplateHandle const Template = Library.createTemplate(Desc);
    REQUIRE(Template.isValid());
    MaterialTemplate const* T = Library.get(Template);
    REQUIRE(T != nullptr);

    uint32_t const Mat4Idx    = findParamIndex(Library, Template, ParamNames::Mat4Param);
    uint32_t const AmbientIdx = findParamIndex(Library, Template, ParamNames::Vec4ParamA);
    uint32_t const FrameIdx   = findParamIndex(Library, Template, ParamNames::Vec4ParamB);
    REQUIRE(Mat4Idx != infra::HandleInvalidIndex);
    REQUIRE(AmbientIdx != infra::HandleInvalidIndex);
    REQUIRE(FrameIdx != infra::HandleInvalidIndex);

    CHECK_EQ(T->ParamOffset[AmbientIdx], 176u);  // 声明序第 1, 偏移仍 176
    CHECK_EQ(T->ParamOffset[FrameIdx], 160u);    // 声明序第 2, 偏移仍 160
    CHECK_EQ(T->ParamOffset[Mat4Idx], 0u);       // 声明序第 3, 偏移仍 0
    CHECK_EQ(T->UniformSize, 192u);
}

TEST_CASE(ManifestOffsetsMatchSceneShaderLayout)
{
    // 修复 C4 新增: 清单偏移与 render::SceneShaderLayout 的 std140 期望一致
    // (offsetof 直证 —— ScenePerFrameUniforms 为标准布局)。
    ShaderManifest const* Manifest = findBuiltinManifest(SceneUnlitShader);
    REQUIRE(Manifest != nullptr);
    ManifestParam const* ViewProj = Manifest->findParam(ParamNames::Mat4Param);
    ManifestParam const* FrameParams = Manifest->findParam(ParamNames::Vec4ParamB);
    ManifestParam const* Ambient = Manifest->findParam(ParamNames::Vec4ParamA);
    REQUIRE(ViewProj != nullptr);
    REQUIRE(FrameParams != nullptr);
    REQUIRE(Ambient != nullptr);

    CHECK_EQ(ViewProj->Offset, static_cast<uint32_t>(offsetof(render::ScenePerFrameUniforms, ViewProj)));
    CHECK_EQ(FrameParams->Offset, static_cast<uint32_t>(offsetof(render::ScenePerFrameUniforms, FrameParams)));
    CHECK_EQ(Ambient->Offset, static_cast<uint32_t>(offsetof(render::ScenePerFrameUniforms, Ambient)));
    CHECK_EQ(ViewProj->Size, 64u);
    CHECK_EQ(FrameParams->Size, 16u);
    CHECK_EQ(Ambient->Size, 16u);
}

TEST_CASE(MixedUboTemplateUsesManifestOffsetsWithOverlap)
{
    // 修复 C4 新增: Count 属于 Lights UBO(set0/binding1), 与 Frame UBO
    // (set0/binding0) 偏移空间重叠 —— 实例 UBO 是跨 UBO 的"值视图"(v1 已知
    // 语义, createTemplate 打印一次性告警); ParamOffset 仍取各自清单偏移
    // (Count@0), UniformSize = max(64, 4) = 64。
    MaterialTemplateDesc Desc;
    Desc.Name   = "MixedUboTest";
    Desc.Shader = std::string(SceneUnlitShader);
    Desc.Params = {
        ParamDefault{ std::string(ParamNames::Mat4Param), EParamType::Mat4, {}, {} },
        ParamDefault{ std::string("Count"), EParamType::UInt, {}, {} },
    };
    MaterialLibrary Library;
    MaterialTemplateHandle const Template = Library.createTemplate(Desc);
    REQUIRE(Template.isValid());
    MaterialTemplate const* T = Library.get(Template);
    REQUIRE(T != nullptr);

    uint32_t const Mat4Idx  = findParamIndex(Library, Template, ParamNames::Mat4Param);
    uint32_t const CountIdx = findParamIndex(Library, Template, "Count");
    REQUIRE(Mat4Idx != infra::HandleInvalidIndex);
    REQUIRE(CountIdx != infra::HandleInvalidIndex);

    CHECK_EQ(T->ParamOffset[Mat4Idx], 0u);
    CHECK_EQ(T->ParamOffset[CountIdx], 0u);   // 跨 UBO 偏移重叠(v1 值视图语义)
    CHECK_EQ(T->UniformSize, 64u);
}

TEST_CASE(SetTypeValidationRejectsMismatchedSetters)
{
    // 修复 M4: setFloat 拒绝矩阵(单独写 m00 无矩阵语义); setVec4 拒绝标量
    // (4B 有效槽被 16B 写)与矩阵; setMat4 仅 Mat4 —— 类型不符一次性告警并
    // 忽略写入(返回 false)。非矩阵向量经 setFloat 写前导分量保持 v1 语义。
    MaterialLibrary Library;
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    REQUIRE(Template.isValid());
    REQUIRE(Instance.isValid());

    CHECK(!Library.setFloat(Instance, ParamNames::Mat4Param, 1.0f));
    CHECK(!Library.setVec4(Instance, ParamNames::Mat4Param, {1.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(!Library.setMat4(Instance, ParamNames::Vec4ParamB, std::array<float, 16>{}));
    // 合法写入不受影响: setFloat 写向量前导分量, setVec4 写 Vec4 前 4 分量。
    REQUIRE(Library.setFloat(Instance, ParamNames::Vec4ParamB, 7.0f));
    REQUIRE(Library.setVec4(Instance, ParamNames::Vec4ParamB, {1.0f, 2.0f, 3.0f, 4.0f}));

    // 标量槽(Count, UInt)拒绝 16B 向量写与矩阵写。
    MaterialTemplateDesc ScalarDesc;
    ScalarDesc.Name   = "ScalarCheck";
    ScalarDesc.Shader = std::string(SceneUnlitShader);
    ScalarDesc.Params = {
        ParamDefault{ std::string("Count"), EParamType::UInt, {}, {} },
    };
    MaterialTemplateHandle const ScalarTemplate = Library.createTemplate(ScalarDesc);
    MaterialInstanceHandle const ScalarInstance = Library.createInstance(ScalarTemplate);
    REQUIRE(ScalarTemplate.isValid());
    REQUIRE(ScalarInstance.isValid());
    CHECK(!Library.setVec4(ScalarInstance, "Count", {1.0f, 2.0f, 3.0f, 4.0f}));
    CHECK(!Library.setMat4(ScalarInstance, "Count", std::array<float, 16>{}));
}

TEST_CASE(SetMat4ColumnMajorAndRowMajorTranspose)
{
    // 同步路径: 列主序数组写 64B 值槽; 行主序 Mat4f 重载内部转置为列主序。
    MaterialLibrary Library;
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const Mat4Idx = findParamIndex(Library, Template, ParamNames::Mat4Param);
    REQUIRE(Mat4Idx != infra::HandleInvalidIndex);

    std::array<float, 16> ColumnMajor{};
    for (uint32_t I = 0; I < 16; ++I) {
        ColumnMajor[I] = static_cast<float>(I + 1);
    }
    REQUIRE(Library.setMat4(Instance, ParamNames::Mat4Param, ColumnMajor));
    CHECK(Library.get(Instance)->Values[Mat4Idx] == ColumnMajor);

    infra::Mat4f M = infra::Mat4f::zero();
    for (uint32_t Row = 0; Row < 4; ++Row) {
        for (uint32_t Col = 0; Col < 4; ++Col) {
            M[Row][Col] = static_cast<float>(Row * 4 + Col + 1);
        }
    }
    REQUIRE(Library.setMat4(Instance, ParamNames::Mat4Param, M));
    std::array<float, 16> const& Stored = Library.get(Instance)->Values[Mat4Idx];
    for (uint32_t Col = 0; Col < 4; ++Col) {
        for (uint32_t Row = 0; Row < 4; ++Row) {
            // 列主序: 第 Col 列 4 分量连续(索引 Col*4+Row), 与 HLSL float4x4 一致。
            CHECK_EQ(Stored[Col * 4 + Row], M[Row][Col]);
        }
    }
}

// ============================================================================
// 2) 同步路径(通道未启用): 行为与 v1 不变
// ============================================================================

TEST_CASE(SyncPathWithoutChannelBehavesAsBefore)
{
    MaterialLibrary Library;
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const FrameIdx = findParamIndex(Library, Template, ParamNames::Vec4ParamB);
    REQUIRE(FrameIdx != infra::HandleInvalidIndex);

    MaterialInstance* I = Library.get(Instance);
    REQUIRE(I != nullptr);
    CHECK(I->Pending == nullptr);          // 无待定通道
    I->Dirty = false;                      // 白盒: 抹平创建期脏标记
    uint64_t const VersionBefore = I->Version;

    // 直接落地: 值槽更新、Dirty 置位、版本 +1 —— 与 v1 语义一致。
    REQUIRE(Library.setFloat(Instance, ParamNames::Vec4ParamB, 9.0f));
    CHECK(I->Dirty);
    CHECK_EQ(I->Version, VersionBefore + 1u);
    CHECK_EQ(I->Values[FrameIdx][0], 9.0f);

    // applyPending 无队列可排 → no-op(0 条, 不改状态)。
    uint64_t const VersionAfterSet = I->Version;
    CHECK_EQ(Library.applyPending(), 0u);
    CHECK_EQ(I->Version, VersionAfterSet);
}

TEST_CASE(SetParamInvalidNameRejectedBothModes)
{
    // 无效名字/类型拒绝写: 待定通道下不产生命令, 同步路径下不改值槽。
    MaterialLibrary Library;
    Library.enablePendingChannel();        // 待定模式同样校验
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);

    CHECK(!Library.setFloat(Instance, "NoSuchParam", 1.0f));
    CHECK(!Library.setVec4(Instance, "NoSuchParam", {1.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(!Library.setMat4(Instance, "NoSuchParam", std::array<float, 16>{}));
    CHECK(!Library.setTexture(Instance, "NoSuchParam", nullptr));
    CHECK_EQ(Library.applyPending(), 0u);  // 校验失败不产生待定命令

    // 类型拒绝: setMat4 仅 Mat4 参数; setTexture 仅纹理参数。
    CHECK(!Library.setMat4(Instance, ParamNames::Vec4ParamB, std::array<float, 16>{}));
    CHECK(!Library.setTexture(Instance, ParamNames::Vec4ParamB, nullptr));
    CHECK_EQ(Library.applyPending(), 0u);
}

// ============================================================================
// 3) 待定参数通道(报告 §5.2 方案 A)
// ============================================================================

TEST_CASE(PendingChannelAffectsOnlyInstancesCreatedAfterEnable)
{
    MaterialLibrary Library;
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const SyncInst = Library.createInstance(Template);   // 通道未启用

    Library.enablePendingChannel();
    MaterialInstanceHandle const PendingInst = Library.createInstance(Template); // 通道已启用

    CHECK(Library.get(SyncInst)->Pending == nullptr);    // 同步落地路径
    CHECK(Library.get(PendingInst)->Pending != nullptr); // 仅入队路径
}

TEST_CASE(PendingSetFloatNotLandedUntilApply)
{
    MaterialLibrary Library;
    Library.enablePendingChannel();        // 装配期启用(先于 createInstance)
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const FrameIdx = findParamIndex(Library, Template, ParamNames::Vec4ParamB);
    REQUIRE(FrameIdx != infra::HandleInvalidIndex);

    MaterialInstance* I = Library.get(Instance);
    REQUIRE(I != nullptr);
    I->Dirty = false;                      // 白盒: 抹平创建期脏标记
    uint64_t const VersionBefore = I->Version;

    // setFloat 只入队: 值槽未变、无脏标记、版本不动。
    REQUIRE(Library.setFloat(Instance, ParamNames::Vec4ParamB, 7.0f));
    CHECK(!I->Dirty);
    CHECK_EQ(I->Version, VersionBefore);
    CHECK_EQ(I->Values[FrameIdx][0], 0.0f);

    // 渲染线程帧首落地: 标量写 x, Dirty 置位, 版本 +1。
    size_t const Landed = Library.applyPending();
    CHECK_EQ(Landed, 1u);
    CHECK(I->Dirty);
    CHECK_EQ(I->Version, VersionBefore + 1u);
    CHECK_EQ(I->Values[FrameIdx][0], 7.0f);
    CHECK_EQ(I->Values[FrameIdx][1], 0.0f);   // 其余分量保持默认
}

TEST_CASE(PendingSameParamLastCommandWins)
{
    MaterialLibrary Library;
    Library.enablePendingChannel();
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const FrameIdx = findParamIndex(Library, Template, ParamNames::Vec4ParamB);
    REQUIRE(FrameIdx != infra::HandleInvalidIndex);

    REQUIRE(Library.setFloat(Instance, ParamNames::Vec4ParamB, 1.0f));
    REQUIRE(Library.setFloat(Instance, ParamNames::Vec4ParamB, 2.0f));
    REQUIRE(Library.setFloat(Instance, ParamNames::Vec4ParamB, 3.0f));

    CHECK_EQ(Library.applyPending(), 3u);              // 全部按序落地
    CHECK_EQ(Library.get(Instance)->Values[FrameIdx][0], 3.0f);   // 末条生效
}

TEST_CASE(PendingMixedCommandsLandInFifoOrder)
{
    // setVec4/setMat4/setFloat 混流入队 → applyPending 逐条按序落地。
    MaterialLibrary Library;
    Library.enablePendingChannel();
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const Mat4Idx    = findParamIndex(Library, Template, ParamNames::Mat4Param);
    uint32_t const AmbientIdx = findParamIndex(Library, Template, ParamNames::Vec4ParamA);
    uint32_t const FrameIdx   = findParamIndex(Library, Template, ParamNames::Vec4ParamB);
    REQUIRE(Mat4Idx != infra::HandleInvalidIndex);

    std::array<float, 4> const Ambient{0.25f, 0.5f, 0.75f, 1.0f};
    std::array<float, 16> Mat{};
    for (uint32_t I = 0; I < 16; ++I) {
        Mat[I] = static_cast<float>(100 + I);
    }

    REQUIRE(Library.setVec4(Instance, ParamNames::Vec4ParamA, Ambient));
    REQUIRE(Library.setMat4(Instance, ParamNames::Mat4Param, Mat));
    REQUIRE(Library.setFloat(Instance, ParamNames::Vec4ParamB, 42.0f));
    CHECK_EQ(Library.applyPending(), 3u);

    MaterialInstance const* I = Library.get(Instance);
    REQUIRE(I != nullptr);
    // Vec4 写前 4 分量, 其余保持默认 0。
    std::array<float, 16> const ExpectedAmbient{0.25f, 0.5f, 0.75f, 1.0f,
                                                0.0f, 0.0f, 0.0f, 0.0f,
                                                0.0f, 0.0f, 0.0f, 0.0f,
                                                0.0f, 0.0f, 0.0f, 0.0f};
    CHECK(I->Values[AmbientIdx] == ExpectedAmbient);
    CHECK(I->Values[Mat4Idx] == Mat);
    CHECK_EQ(I->Values[FrameIdx][0], 42.0f);
}

TEST_CASE(PendingSetTextureEnqueuedAndLanded)
{
    MaterialLibrary Library;
    Library.enablePendingChannel();
    // 纹理参数不在内置清单中 → createTemplate 告警并记打包哨兵(见文件头注),
    // 实例纹理槽仍可经 setTexture 使用(与 v1 语义一致)。
    MaterialTemplateHandle const Template = Library.createTemplate(makeTextureTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const TexIdx = findParamIndex(Library, Template, ParamNames::TextureParam);
    REQUIRE(TexIdx != infra::HandleInvalidIndex);
    CHECK_EQ(Library.get(Template)->ParamOffset[TexIdx], ~0u);   // 纹理不进 UBO

    std::shared_ptr<pictor::rhi::RTexture> const Token = makeTextureToken();
    long const UseCountBefore = Token.use_count();

    // 入队: 未落地前纹理槽仍为默认(nullptr)。
    REQUIRE(Library.setTexture(Instance, ParamNames::TextureParam, Token));
    CHECK(Library.getTexture(Instance, ParamNames::TextureParam) == nullptr);

    // 落地: 纹理槽换入令牌(所有权随队列槽位移交), TexturesDirty 置位。
    CHECK_EQ(Library.applyPending(), 1u);
    MaterialInstance const* I = Library.get(Instance);
    REQUIRE(I != nullptr);
    CHECK(I->TexturesDirty);
    CHECK(I->Textures[TexIdx].get() == Token.get());            // 身份一致
    CHECK_EQ(Token.use_count(), UseCountBefore + 1L);           // 控制块共享
    std::shared_ptr<pictor::rhi::RTexture> const Read = Library.getTexture(Instance, ParamNames::TextureParam);
    CHECK(Read.get() == Token.get());
}

TEST_CASE(SetTextureNameLandsNameSlot)
{
    // 惰性绑定: setTextureName 写名字槽(TextureNames), 纹理槽清空; 待定通道
    // 下经队列落地(applyPending 后名字可见), 同步路径直接落地。
    MaterialLibrary Library;
    Library.enablePendingChannel();
    MaterialTemplateHandle const Template = Library.createTemplate(makeTextureTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const TexIdx = findParamIndex(Library, Template, ParamNames::TextureParam);
    REQUIRE(TexIdx != infra::HandleInvalidIndex);

    REQUIRE(Library.setTextureName(Instance, ParamNames::TextureParam, "assets/textures/foo.png"));
    // 未落地: 名字槽仍为空。
    MaterialInstance const* I = Library.get(Instance);
    REQUIRE(I != nullptr);
    CHECK_EQ(I->TextureNames[TexIdx], "");

    CHECK_EQ(Library.applyPending(), 1u);
    I = Library.get(Instance);
    CHECK_EQ(I->TextureNames[TexIdx], "assets/textures/foo.png");
    CHECK(I->Textures[TexIdx] == nullptr);   // 纹理对象由 binder 按名落地
    CHECK(I->TexturesDirty);

    // 同步路径(通道未启用实例): 直接落地。
    MaterialLibrary SyncLibrary;
    MaterialTemplateHandle const SyncTemplate = SyncLibrary.createTemplate(makeTextureTemplateDesc());
    MaterialInstanceHandle const SyncInstance = SyncLibrary.createInstance(SyncTemplate);
    uint32_t const SyncIdx = findParamIndex(SyncLibrary, SyncTemplate, ParamNames::TextureParam);
    REQUIRE(SyncIdx != infra::HandleInvalidIndex);
    CHECK(SyncLibrary.setTextureName(SyncInstance, ParamNames::TextureParam, "bar.png"));
    CHECK_EQ(SyncLibrary.get(SyncInstance)->TextureNames[SyncIdx], "bar.png");

    // 类型拒绝: 值类参数不接受纹理名。
    CHECK(!SyncLibrary.setTextureName(SyncInstance, ParamNames::Vec4ParamA, "x.png"));
}

TEST_CASE(PendingQueueFullDropsNewestCommand)
{
    MaterialLibrary Library;
    Library.enablePendingChannel();
    MaterialTemplateHandle const Template = Library.createTemplate(makeTemplateDesc());
    MaterialInstanceHandle const Instance = Library.createInstance(Template);
    uint32_t const FrameIdx = findParamIndex(Library, Template, ParamNames::Vec4ParamB);
    REQUIRE(FrameIdx != infra::HandleInvalidIndex);

    // 容量 64: 前 64 条入队成功, 第 65 条队满返回 false(丢新命令)。
    bool AllAccepted = true;
    for (uint32_t I = 1; I <= PendingMaterialParams::Capacity; ++I) {
        AllAccepted = AllAccepted
            && Library.setFloat(Instance, ParamNames::Vec4ParamB, static_cast<float>(I));
    }
    CHECK(AllAccepted);
    CHECK(!Library.setFloat(Instance, ParamNames::Vec4ParamB, 65.0f));

    // 排空后末条(第 64 条)生效; 被丢弃的第 65 条不生效。
    CHECK_EQ(Library.applyPending(), size_t(PendingMaterialParams::Capacity));
    CHECK_EQ(Library.get(Instance)->Values[FrameIdx][0], 64.0f);
}
