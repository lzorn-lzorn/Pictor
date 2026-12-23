#pragma once
// ============================================================================
// RenderSettings.hpp — 渲染设置与质量档
// ============================================================================
//
// RenderSettings 是渲染器的"刻度盘": 质量档映射到阴影/聚类/粒子/后处理
// 的具体预算, 运行时修改经 setSettings 使帧图计划缓存失效并重编。
// 任何字段变化后调用 bump() 推进版本号(或由 RenderService 代为调用)。
//
// W6 后处理配置两级拆分(报告 §5.3):
//   开关级 = PostSettings(成员 Post): 改变帧图结构 → bump/Version 失效 → 重编 RDG;
//   数值级 = PostProcessParams(成员 PostProcess): ≤64B 每帧值快照 → 帧级 UBO
//            占位段(SceneShaderLayout.hpp 的 PostProcess 段, M3 填语义),
//            不参与构图哈希, 变化不触发重编。

#include <array>
#include <cstdint>
#include <string>

namespace pictor::mirfak {

// ============================================================================
// W6: 后处理数值级参数(报告 §5.3 规格)
// ============================================================================
// 开关改变图结构(触发成本高), 数值只改 uniform(触发成本低), 必须分开。
// 本结构为每帧值快照: 由渲染图 writePerFrameUniforms 拷贝进帧级 UBO 的
// PostProcess 占位段; 局部后处理体积(后续)经场景实例 + 相机位置剔除合并。
struct PostProcessParams
{
    std::array<float, 4> BloomThreshold{1.0f, 0.0f, 0.0f, 0.0f};  // 亮度提取阈值(x = soft-knee 阈值, yzw 预留)
    std::array<float, 4> Exposure{1.0f, 0.0f, 0.0f, 0.0f};        // 曝光(x = 曝光倍率, yzw 预留)
    std::array<float, 4> ToneMapParams{0.0f, 0.0f, 0.0f, 0.0f};   // ACES 色调映射参数(M3 填语义)
    std::array<float, 4> SsaoParams{0.0f, 0.0f, 0.0f, 0.0f};      // SSAO/GTAO 参数(M3 填语义)
};
// 帧级 UBO 的 PostProcess 占位段容量 = 64B; 超出即违反布局契约。
static_assert(sizeof(PostProcessParams) <= 64, "PostProcessParams 须 ≤64B(帧级 UBO 占位段容量)");

struct RenderSettings
{
    // WIP/未接入(评审修复 2026-12-24 标注现状): 质量档枚举当前无消费方 ——
    // 阴影/后处理预算由 MaxShadowedLights 与 Post 显式驱动; 字段保留, 待
    // 质量档映射(预算 → 各开关)落地后消费。
    enum class EQuality : uint8_t {
        Low,     // 无阴影、最小后处理
        Medium,  // 1 级联阴影 + SSAO
        High,    // CSM 4 级联 + 全套后处理
        Epic,    // 最高预算(未来: 光线追踪开关)
    };

    struct PostSettings
    {
        bool TAA{false};
        bool SSAO{false};
        bool Bloom{false};
        bool SSR{false};
        bool DepthOfField{false};
        bool MotionBlur{false};
        float BloomStrength{0.5f};    // Bloom 合成强度(场景色 + Bloom×Strength)
        float BloomThreshold{1.0f};   // Bloom 亮度提取 soft-knee 阈值
    };

    // WIP/未接入(评审修复 2026-12-24 标注现状): 当前无消费方, 保留字段待
    // 质量档映射落地后消费。
    EQuality Quality{EQuality::High};
    PostSettings Post;                  // 开关级: 后处理开关(质量档之上的显式覆盖; 变化 → bump 重编 RDG)
    PostProcessParams PostProcess;      // 数值级: 后处理数值(每帧快照 → 帧级 UBO PostProcess 段, 不触发重编)

    // WIP/未接入(评审修复 2026-12-24 标注现状): 动态分辨率钩子, 当前帧图按
    // 交换链像素尺寸构图, 无消费方; 字段保留待动态分辨率接入。
    float RenderScale{1.0f};            // 渲染分辨率缩放(动态分辨率钩子)
    uint32_t UILogicalWidth{0};         // UI 逻辑尺寸(逻辑点; 0 = 交换链像素 → DPI=1)
    uint32_t UILogicalHeight{0};
    float UIDpiScale{1.0f};             // UI 逻辑点 → 像素缩放(Retina ≥1; ≤0 = 按逻辑/像素推断)
    // 在途帧数(必须与 RhiSystem 槽位数一致; 评审修复 2026-12-24: RenderService::
    // initialize 校验 —— 不一致时告警并以 RhiSystem::framesInFlight() 为准)。
    uint32_t MaxFramesInFlight{2};
    uint32_t ShadowMapSize{2048};
    uint32_t MaxShadowedLights{8};
    // WIP/未接入(评审修复 2026-12-24 标注现状): 调试层开关, RHI 初始化路径
    // 未读取该字段(校验层启用由 RHI 侧自行决定); 字段保留待接入。
    bool ValidationEnabled{false};      // 调试层开关(由 RHI 后端消费)

    /**
     * 着色器热重载目录(空 = 禁用)。非空时渲染线程每 60 帧轮询一次
     * 该目录下 *.spv 的修改时间并重载变化模块(见 ShaderLibrary::pollHotReload)。
     * Debug 构建把内建 .spv 拷贝到可执行目录旁的 shaders/ 子目录供演示。
     */
    std::string ShaderDir{};

    /** @brief 推进设置版本(帧图计划缓存按此失效)。 */
    void bump() noexcept { ++Version; }
    uint64_t Version{0};
};

} // namespace pictor::mirfak
