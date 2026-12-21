#pragma once
// ============================================================================
// RenderSettings.hpp — 渲染设置与质量档
// ============================================================================
//
// RenderSettings 是渲染器的"刻度盘": 质量档映射到阴影/聚类/粒子/后处理
// 的具体预算, 运行时修改经 setSettings 使帧图计划缓存失效并重编。
// 任何字段变化后调用 bump() 推进版本号(或由 RenderService 代为调用)。

#include <cstdint>

namespace pictor::mirfak {

struct RenderSettings
{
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
    };

    EQuality Quality{EQuality::High};
    PostSettings Post;                  // 后处理开关(质量档之上的显式覆盖)

    float RenderScale{1.0f};            // 渲染分辨率缩放(动态分辨率钩子)
    uint32_t UiLogicalWidth{0};         // UI 逻辑尺寸(逻辑点; 0 = 交换链像素 → DPI=1)
    uint32_t UiLogicalHeight{0};
    uint32_t MaxFramesInFlight{2};      // 在途帧数(须与 RhiSystem 槽位数一致)
    uint32_t ShadowMapSize{2048};
    uint32_t MaxShadowedLights{8};
    bool ValidationEnabled{false};      // 调试层开关(由 RHI 后端消费)

    /** @brief 推进设置版本(帧图计划缓存按此失效)。 */
    void bump() noexcept { ++Version; }
    uint64_t Version{0};
};

} // namespace pictor::mirfak
