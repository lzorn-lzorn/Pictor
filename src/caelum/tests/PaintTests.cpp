// PaintTests.cpp — 绘制记录(§4): 图元网格/批次/裁剪/透明度/变换/稳态零重建.

#include "TestUi.hpp"

namespace caelum::test {

namespace {

bool Near(float L, float R)
{
    return std::fabs(L - R) <= 1e-3f;
}

// 空渲染器: 满足 IUIRenderer 接口的头less 记录器(测试用).
class NullRenderer : public IUIRenderer
{
public:
    bool CanBeginFrame(UIFrameInfo const&) override { return true; }
    void SubmitDrawList(UIDrawList const& List, bool Reuse) override
    {
        ++Submits;
        if (Reuse)
        {
            ++ReuseSubmits;
        }
        Recorded = List;
    }
    void EndFrame() override {}
    EUIMode GetUIMode() const noexcept override { return EUIMode::Retained; }
    TextureHandle CreateTexture(UITextureData const&) override { return {++NextTexture}; }
    void UpdateTexture(TextureHandle, UITextureUpdate const&) override {}
    void DestroyTexture(TextureHandle) override {}

    int Submits{0};
    int ReuseSubmits{0};
    UIDrawList Recorded;
    std::uint64_t NextTexture{0};
};

} // namespace

CAELUM_TEST(FillRectMesh)
{
    UIDrawList List;
    PaintContext Ctx(List);
    Ctx.FillRect({0, 0, 100, 50}, {1, 0, 0, 1});

    CAELUM_CHECK_EQ(List.Vertices.size(), 4u);
    CAELUM_CHECK_EQ(List.Indices.size(), 6u);
    CAELUM_CHECK_EQ(List.Batches.size(), 1u);
    CAELUM_CHECK(List.Batches[0].Texture == TextureHandle{0});
    CAELUM_CHECK(!List.Batches[0].Clip.has_value());   // 裸上下文栈底无裁剪
    List.Validate();                                   // 调试合同通过
}

CAELUM_TEST(BatchMergesSameTextureClip)
{
    UIDrawList List;
    PaintContext Ctx(List);
    Ctx.FillRect({0, 0, 10, 10}, {1, 1, 1, 1});
    Ctx.FillRect({20, 0, 10, 10}, {1, 1, 1, 1});
    CAELUM_CHECK_EQ(List.Batches.size(), 1u);   // 同纹理同裁剪 → 合并
    CAELUM_CHECK_EQ(List.Indices.size(), 12u);
    List.Validate();
}

CAELUM_TEST(ClipStackAndIgnoreParent)
{
    UIDrawList List;
    PaintContext Ctx(List);
    Ctx.PushClip({0, 0, 50, 50});
    Ctx.FillRect({0, 0, 10, 10}, {1, 1, 1, 1});
    CAELUM_CHECK(List.Batches.back().Clip == std::optional<Rect>({0, 0, 50, 50}));

    // 评审 P2-5 契约: IgnoreParentClip = 只取自身矩形(而非完全无裁剪).
    Ctx.PushClip({0, 0, 5, 5}, /*IgnoreParentClip*/ true);
    Ctx.FillRect({0, 0, 1, 1}, {1, 1, 1, 1});
    CAELUM_CHECK(List.Batches.back().Clip == std::optional<Rect>({0, 0, 5, 5}));
    Ctx.PopClip();
    Ctx.PopClip();
    List.Validate();
}

CAELUM_TEST(ClipIntersectsAndBakesToRootSpace)
{
    UIDrawList List;
    PaintContext Ctx(List);

    // 嵌套裁剪: 与父相交(半开区间).
    Ctx.PushClip({0, 0, 10, 10});
    Ctx.PushClip({2, 2, 20, 20});
    Ctx.FillRect({0, 0, 30, 30}, {1, 1, 1, 1});
    CAELUM_CHECK(List.Batches.back().Clip == std::optional<Rect>({2, 2, 8, 8}));
    Ctx.PopClip();
    Ctx.PopClip();

    // 平移下的裁剪烘焙: 裁剪与顶点同处根空间(评审 P2-5).
    Ctx.PushTransform(WidgetGeometry::Translation({100, 50}));
    Ctx.PushClip({0, 0, 10, 10});
    Ctx.FillRect({0, 0, 10, 10}, {1, 1, 1, 1});
    CAELUM_CHECK(List.Batches.back().Clip == std::optional<Rect>({100, 50, 10, 10}));
    Ctx.PopClip();
    Ctx.PopTransform();
    List.Validate();
}

CAELUM_TEST(OpacityModulatesTint)
{
    UIDrawList List;
    PaintContext Ctx(List);
    Ctx.PushOpacity(0.5f);
    Ctx.FillRect({0, 0, 10, 10}, {1, 1, 1, 1});
    Ctx.PopOpacity();
    CAELUM_CHECK(Near(List.Vertices[0].Tint.A, 0.5f));
}

CAELUM_TEST(TransformBakesPosition)
{
    UIDrawList List;
    PaintContext Ctx(List);
    Ctx.PushTransform(WidgetGeometry::Translation({100, 50}));
    Ctx.FillRect({0, 0, 10, 10}, {1, 1, 1, 1});
    Ctx.PopTransform();
    CAELUM_CHECK(Near(List.Vertices[0].Position.X, 100));
    CAELUM_CHECK(Near(List.Vertices[0].Position.Y, 50));
    CAELUM_CHECK(Near(List.Vertices[2].Position.X, 110));   // 右下角
    CAELUM_CHECK(Near(List.Vertices[2].Position.Y, 60));
}

CAELUM_TEST(SteadyStateZeroRebuild)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {100, 100};
    Box->Tint = {0, 0.5f, 1, 1};
    Attach(*Root, std::move(Box));

    CAELUM_CHECK(Root->Frame());           // 首帧: 脏 → 重建
    const std::size_t Vertices = Root->GetDrawList().Vertices.size();
    CAELUM_CHECK(Vertices > 0);
    Root->GetDrawList().Validate();

    CAELUM_CHECK_FALSE(Root->Frame());     // 稳态: 零重建(§4.4/§15.1)
    CAELUM_CHECK_EQ(Root->GetDrawList().Vertices.size(), Vertices);
}

CAELUM_TEST(RendererReuseHintContract)
{
    NullRenderer Renderer;
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {100, 100};
    Attach(*Root, std::move(Box));

    // 引擎侧提交协议: Frame 返回 true → 提交(Reuse=false); false → 复用(Reuse=true).
    if (Root->Frame())
    {
        Renderer.SubmitDrawList(Root->GetDrawList(), false);
    }
    CAELUM_CHECK_FALSE(Root->Frame());
    Renderer.SubmitDrawList(Root->GetDrawList(), true);
    CAELUM_CHECK_EQ(Renderer.Submits, 2);
    CAELUM_CHECK_EQ(Renderer.ReuseSubmits, 1);
}

CAELUM_TEST(ButtonPaintProducesBatches)
{
    auto Root = MakeRoot();
    auto Btn = std::make_unique<Button>();
    Btn->SetBounds({0, 0, 120, 40});
    static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Btn));
    CAELUM_CHECK(Root->Frame());
    CAELUM_CHECK_FALSE(Root->GetDrawList().Batches.empty());
    Root->GetDrawList().Validate();
}

} // namespace caelum::test
