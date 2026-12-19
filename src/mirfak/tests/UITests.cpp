// UITests.cpp — UI 绘制协议与立即模式测试(纯 CPU, 零 GPU 依赖)。
// ============================================================================
//
// 覆盖:
//   1. pushRect 单矩形: 顶点/索引/命令数量与区间、Validate 通过;
//   2. 多矩形: 命令区间连续覆盖;
//   3. 立即模式按钮: 无输入不点击 / 点击命中 / 窗口外的按钮不响应;
//   4. 滑条: 拖动到 50% 位置 → 值 ≈ 中值; Min>Max 时值 clamp 且不崩;
//   5. 窗口裁剪: BeginWindow 内全部命令带 Clip 且裁剪在窗口矩形内;
//   6. Validate 失败路径: IndexCount 非 3 的倍数 / 顶点越界 / 区间不连续。

#include "TestFramework.h"

#include <mirfak/ui/Immediate.hpp>
#include <mirfak/ui/UI.hpp>

#include <cstdint>
#include <optional>

using namespace pictor::mirfak::ui;

PICTOR_TEST_CASE(UI_pushRect_SingleRect)
{
    UIDrawList List;
    pushRect(List, Rect{10.0f, 20.0f, 100.0f, 50.0f}, infra::LinearColor4D{1.0f, 0.5f, 0.25f, 1.0f});

    PICTOR_CHECK_EQ(List.Vertices.size(), size_t(4));
    PICTOR_CHECK_EQ(List.Indices.size(), size_t(6));
    PICTOR_CHECK_EQ(List.Commands.size(), size_t(1));

    PICTOR_CHECK_EQ(List.Commands[0].FirstVertex, 0u);
    PICTOR_CHECK_EQ(List.Commands[0].VertexCount, 4u);
    PICTOR_CHECK_EQ(List.Commands[0].FirstIndex, 0u);
    PICTOR_CHECK_EQ(List.Commands[0].IndexCount, 6u);
    PICTOR_CHECK(!List.Commands[0].Clip.has_value());

    // 顶点: 四角位置 + UV + 同色
    PICTOR_CHECK_NEAR(List.Vertices[0].X, 10.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[0].Y, 20.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[1].X, 110.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[1].Y, 20.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[2].X, 110.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[2].Y, 70.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[3].X, 10.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[3].Y, 70.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[0].U, 0.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[1].U, 1.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[2].V, 1.0f, 1e-6);
    PICTOR_CHECK_NEAR(List.Vertices[3].V, 1.0f, 1e-6);
    for (uint32_t I = 0; I < 4; ++I) {
        PICTOR_CHECK_NEAR(List.Vertices[I].R, 1.0f, 1e-6);
        PICTOR_CHECK_NEAR(List.Vertices[I].G, 0.5f, 1e-6);
        PICTOR_CHECK_NEAR(List.Vertices[I].B, 0.25f, 1e-6);
        PICTOR_CHECK_NEAR(List.Vertices[I].A, 1.0f, 1e-6);
    }

    // 索引: (0,1,2) (0,2,3)
    PICTOR_CHECK_EQ(List.Indices[0], 0u);
    PICTOR_CHECK_EQ(List.Indices[1], 1u);
    PICTOR_CHECK_EQ(List.Indices[2], 2u);
    PICTOR_CHECK_EQ(List.Indices[3], 0u);
    PICTOR_CHECK_EQ(List.Indices[4], 2u);
    PICTOR_CHECK_EQ(List.Indices[5], 3u);

    PICTOR_CHECK(List.validate());
}

PICTOR_TEST_CASE(UI_pushRect_CommandContiguity)
{
    UIDrawList List;
    pushRect(List, Rect{0.0f, 0.0f, 10.0f, 10.0f}, infra::LinearColor4D::white());
    pushRect(List, Rect{20.0f, 20.0f, 30.0f, 30.0f}, infra::LinearColor4D::red(),
             std::optional<Rect>{Rect{0.0f, 0.0f, 64.0f, 64.0f}}, 4.0f, 1, true);
    pushRect(List, Rect{5.0f, 5.0f, 8.0f, 8.0f}, infra::LinearColor4D::green());

    PICTOR_CHECK_EQ(List.Vertices.size(), size_t(12));
    PICTOR_CHECK_EQ(List.Indices.size(), size_t(18));
    PICTOR_CHECK_EQ(List.Commands.size(), size_t(3));

    // 顶点/索引区间连续覆盖
    PICTOR_CHECK_EQ(List.Commands[0].FirstVertex, 0u);
    PICTOR_CHECK_EQ(List.Commands[0].FirstIndex, 0u);
    PICTOR_CHECK_EQ(List.Commands[1].FirstVertex, 4u);
    PICTOR_CHECK_EQ(List.Commands[1].FirstIndex, 6u);
    PICTOR_CHECK_EQ(List.Commands[2].FirstVertex, 8u);
    PICTOR_CHECK_EQ(List.Commands[2].FirstIndex, 12u);

    // 第二条命令的 Clip / 圆角 / 纹理槽位被正确记录
    PICTOR_CHECK(List.Commands[1].Clip.has_value());
    PICTOR_CHECK_NEAR(List.Commands[1].CornerRadius, 4.0f, 1e-6);
    PICTOR_CHECK_EQ(List.Commands[1].TextureSlot, 1u);
    PICTOR_CHECK(List.Commands[1].Textured);

    PICTOR_CHECK(List.validate());
}

PICTOR_TEST_CASE(UI_Immediate_ButtonClicks)
{
    ImmediateContext Context;

    // 无输入 → 不点击
    Context.begin(800.0f, 600.0f, {});
    bool const NoInput = Context.button(Rect{100.0f, 100.0f, 120.0f, 40.0f});
    Context.end();
    PICTOR_CHECK(!NoInput);

    // 注入点击(按钮内): Lmb=true, LmbHeld=false → 点击
    ImmediateContext::Input Click;
    Click.MouseX = 150.0f;
    Click.MouseY = 110.0f;
    Click.LeftPressed = true;
    Click.LeftHeld = false;
    Context.begin(800.0f, 600.0f, Click);
    bool const Clicked = Context.button(Rect{100.0f, 100.0f, 120.0f, 40.0f});
    Context.end();
    PICTOR_CHECK(Clicked);

    // 窗口外的按钮不响应(裁剪与命中一致)
    Context.begin(800.0f, 600.0f, Click);
    PICTOR_CHECK(Context.beginWindow("win", Rect{100.0f, 100.0f, 200.0f, 200.0f}));
    bool const Outside = Context.button(Rect{400.0f, 100.0f, 80.0f, 40.0f});
    Context.endWindow();
    Context.end();
    PICTOR_CHECK(!Outside);
}

PICTOR_TEST_CASE(UI_Immediate_SliderDrag)
{
    ImmediateContext Context;

    // 按住拖动到轨道 50% 位置 → 值 ≈ 中值
    ImmediateContext::Input Drag;
    Drag.MouseX = 200.0f; // 轨道 {100,0,200,20} 的中点
    Drag.MouseY = 10.0f;
    Drag.LeftPressed = false;
    Drag.LeftHeld = true;
    Context.begin(800.0f, 600.0f, Drag);
    float Value = 0.0f;
    bool const Active = Context.slider(Rect{100.0f, 0.0f, 200.0f, 20.0f}, &Value, 0.0f, 10.0f);
    Context.end();
    PICTOR_CHECK(Active);
    PICTOR_CHECK_NEAR(Value, 5.0, 0.001);

    // Min > Max: 行为安全(不崩), 值 clamp 进 [min, max]
    Context.begin(800.0f, 600.0f, Drag);
    float Weird = 42.0f;
    bool const Active2 = Context.slider(Rect{100.0f, 0.0f, 200.0f, 20.0f}, &Weird, 10.0f, 0.0f);
    Context.end();
    PICTOR_CHECK(Weird >= 0.0f && Weird <= 10.0f);
    (void)Active2; // 返回值语义不在此断言
}

PICTOR_TEST_CASE(UI_Immediate_WindowClip)
{
    ImmediateContext Context;
    Context.begin(800.0f, 600.0f, {});
    PICTOR_CHECK(Context.beginWindow("clip test", Rect{100.0f, 100.0f, 300.0f, 200.0f}));
    Context.drawRect(Rect{0.0f, 0.0f, 40.0f, 40.0f}, infra::LinearColor4D::red());
    Context.endWindow();
    Context.end();

    UIDrawList const& List = Context.drawList();
    PICTOR_CHECK(!List.Commands.empty());

    // 全部命令带 Clip 且裁剪在窗口矩形内
    for (UIDrawCommand const& Cmd : List.Commands) {
        PICTOR_CHECK(Cmd.Clip.has_value());
        PICTOR_CHECK(Cmd.Clip->X >= 100.0f - 1e-4);
        PICTOR_CHECK(Cmd.Clip->Y >= 100.0f - 1e-4);
        PICTOR_CHECK(Cmd.Clip->right() <= 400.0f + 1e-4);
        PICTOR_CHECK(Cmd.Clip->bottom() <= 300.0f + 1e-4);
    }
    PICTOR_CHECK(List.validate());
}

PICTOR_TEST_CASE(UI_Validate_RejectsBadCommands)
{
    // 索引数非 3 的倍数
    {
        UIDrawList List;
        List.Vertices.resize(8);
        List.Indices.resize(12);
        UIDrawCommand Bad;
        Bad.FirstVertex = 0;
        Bad.VertexCount = 4;
        Bad.FirstIndex = 0;
        Bad.IndexCount = 11; // 11 % 3 != 0
        List.Commands.push_back(Bad);
        PICTOR_CHECK(!List.validate());
    }
    // 顶点区间越界
    {
        UIDrawList List;
        List.Vertices.resize(4);
        List.Indices.resize(6);
        UIDrawCommand Over;
        Over.FirstVertex = 0;
        Over.VertexCount = 8; // 4 顶点列表装不下
        Over.FirstIndex = 0;
        Over.IndexCount = 6;
        List.Commands.push_back(Over);
        PICTOR_CHECK(!List.validate());
    }
    // 命令区间不连续(第二条命令未从第一条终点接续)
    {
        UIDrawList List;
        List.Vertices.resize(12);
        List.Indices.resize(18);
        List.Commands.push_back(UIDrawCommand{0u, 4u, 0u, 6u, std::nullopt, 0u, 0u, 0.0f, false});
        List.Commands.push_back(UIDrawCommand{8u, 4u, 6u, 6u, std::nullopt, 0u, 0u, 0.0f, false}); // FirstVertex 应为 4
        PICTOR_CHECK(!List.validate());
    }
    // 正常列表应通过(对照)
    {
        UIDrawList List;
        pushRect(List, Rect{0.0f, 0.0f, 16.0f, 16.0f}, infra::LinearColor4D::white());
        pushRect(List, Rect{8.0f, 8.0f, 16.0f, 16.0f}, infra::LinearColor4D::white());
        PICTOR_CHECK(List.validate());
    }
}
