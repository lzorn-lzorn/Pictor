// FontServiceTests.cpp — 文本服务/排版引擎/文本控件端到端(headless).
//
// 覆盖: FontService 初始化与图集上传、createTextLayout 字形/度量/光标、
//       TextLayoutEngine 惰性重建与调制色、TextWidget 经 Root 绘制出图集
//       批次、未初始化降级度量. 字体来源: CoreText 匹配 → 常见路径直试;
//       无字体环境直接通过.

#include "TestUi.hpp"

#include <caelum/FontService.hpp>
#include <caelum/TextLayout.hpp>
#include <caelum/TextLayoutEngine.hpp>
#include <caelum/TextWidget.hpp>

#include <infra/platform/font/IFontProvider.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace caelum::test {

namespace {

bool Near(float L, float R)
{
    return std::fabs(L - R) <= 1e-3f;
}

[[nodiscard]] std::string findFontPath()
{
    if (auto Provider = infra::platform::createNativeFontProvider())
    {
        infra::FontMatchRequest Request;
        Request.FamilyName = "Helvetica";
        Request.Weight = 400;
        if (infra::FontMatchResult const Match = Provider->matchFont(Request);
            !Match.Font.SourcePath.empty() && std::filesystem::exists(Match.Font.SourcePath))
        {
            return Match.Font.SourcePath;
        }
    }
#if defined(_WIN32)
    for (char const* Path : { "C:/Windows/Fonts/segoeui.ttf",
                              "C:/Windows/Fonts/arial.ttf",
                              "C:/Windows/Fonts/msyh.ttc" })
#else
    for (char const* Path : { "/System/Library/Fonts/Helvetica.ttc",
                              "/System/Library/Fonts/STHeiti Light.ttc" })
#endif
    {
        if (std::filesystem::exists(Path))
        {
            return Path;
        }
    }
    return {};
}

// 记录渲染器: 保留最后上传的图集像素 + 记录绘制列表 + 计数纹理销毁.
class RecordingRenderer : public IUIRenderer
{
public:
    bool canBeginFrame(UIFrameInfo const&) override { return true; }
    void submitDrawList(UIDrawList const& List, bool Reuse) override
    {
        (void)Reuse;
        Recorded = List;
    }
    void endFrame() override {}
    EUIMode uiMode() const noexcept override { return EUIMode::Retained; }
    TextureHandle createTexture(UITextureData const& Data) override
    {
        AtlasPixels.assign(Data.Pixels.begin(), Data.Pixels.end());
        AtlasWidth = Data.Width;
        AtlasHeight = Data.Height;
        return {++NextTexture};
    }
    void updateTexture(TextureHandle, UITextureUpdate const& Update) override
    {
        LastUpdate.assign(Update.Pixels.begin(), Update.Pixels.end());
    }
    void destroyTexture(TextureHandle) override { ++Destroyed; }

    UIDrawList Recorded;
    std::vector<uint8_t> AtlasPixels;
    std::vector<uint8_t> LastUpdate;
    uint32_t AtlasWidth{0}, AtlasHeight{0};
    uint64_t NextTexture{0};
    int Destroyed{0};
};

} // namespace

CAELUM_TEST(TextWidgetFallsBackWithoutService)
{
    FontService::self().shutdown();   // 保证未初始化
    auto Root = makeRoot();
    auto Widget = std::make_unique<TextWidget>();
    Widget->setText("hello ui");
    Widget->setFontSize(20.0f);
    TextWidget& Ref = *Widget;
    attach(*Root, std::move(Widget));
    Root->frame();
    CAELUM_CHECK(Ref.measure(MeasureConstraints{}).x() > 0);   // 降级等宽度量
    CAELUM_CHECK(Ref.measure(MeasureConstraints{}).y() > 0);
    CAELUM_CHECK(Root->drawList().Batches.empty());            // 降级服务无字形
}

CAELUM_TEST(FontServiceCreatesTextLayout)
{
    std::string const Path = findFontPath();
    if (Path.empty())
    {
        return;   // 无字体环境: 直接通过
    }
    RecordingRenderer Renderer;
    FontService::self().initialize(Renderer);
    FontHandle const Font = FontService::self().loadFont(Path);
    FontService::self().setDefaultFont(Font);

    TextLayout const Layout = FontService::self().createTextLayout(Font, U"Hello", 20.0f);
    CAELUM_CHECK_EQ(Layout.Glyphs.size(), size_t{5});
    CAELUM_CHECK(Layout.Metrics.Width > 0);
    CAELUM_CHECK(Layout.Metrics.Ascent > 0);
    CAELUM_CHECK(Layout.Glyphs[0].Texture.Value != 0);   // 图集纹理已创建
    CAELUM_CHECK(!Layout.Carets.empty());

    // 字形 patch 经 updateTexture 上传, 含非零 alpha 覆盖.
    bool HasCoverage = false;
    for (uint8_t Byte : Renderer.LastUpdate)
    {
        if (Byte != 0)
        {
            HasCoverage = true;
            break;
        }
    }
    CAELUM_CHECK(HasCoverage);
    CAELUM_CHECK(!Renderer.LastUpdate.empty());

    // 光标命中/吸附.
    CAELUM_CHECK(Layout.hitTest({0, 0}) <= 5);
    CAELUM_CHECK(Layout.getCaretRect(0).H > 0);

    FontService::self().shutdown();
    CAELUM_CHECK_EQ(Renderer.Destroyed, 1);   // 关闭即销毁图集页
}

CAELUM_TEST(TextLayoutEngineLazyRebuildAndTint)
{
    std::string const Path = findFontPath();
    if (Path.empty())
    {
        return;
    }
    RecordingRenderer Renderer;
    FontService::self().initialize(Renderer);
    FontService::self().setDefaultFont(FontService::self().loadFont(Path));

    auto Engine = FontService::self().createTextLayoutEngine();
    Engine->setText("Hello");
    float const Small = Engine->measure().x();
    CAELUM_CHECK(Small > 0);

    // 描述变化 → 惰性重建: 字号翻倍, 宽度增大.
    Engine->setFontSize(40.0f);
    CAELUM_CHECK(Engine->measure().x() > Small);

    // 换行约束: 度量与绘制同规则.
    Engine->setFontSize(16.0f);
    Engine->setText("aaa bbb");
    Engine->setMaxWidth(5.0f);
    CAELUM_CHECK(Engine->measure().y() > Engine->measure().x());

    // 绘制: 顶点为图集纹理批次, 灰度字形按 Tint 调制.
    UIDrawList List;
    PaintContext Context(List, &Renderer);
    Engine->setColor({0.5f, 0.5f, 0.5f, 1.0f});
    Engine->paint(Context);
    CAELUM_CHECK(!List.Vertices.empty());
    CAELUM_CHECK(Near(List.Vertices[0].Tint.r(), 0.5f));
    bool HasTextureBatch = false;
    for (UIDrawBatch const& Batch : List.Batches)
    {
        if (Batch.Texture.Value != 0)
        {
            HasTextureBatch = true;
            break;
        }
    }
    CAELUM_CHECK(HasTextureBatch);
    List.validate();

    FontService::self().shutdown();
}

CAELUM_TEST(TextWidgetPaintsGlyphsThroughRoot)
{
    std::string const Path = findFontPath();
    if (Path.empty())
    {
        return;
    }
    RecordingRenderer Renderer;
    FontService::self().initialize(Renderer);
    FontService::self().setDefaultFont(FontService::self().loadFont(Path));

    auto Root = makeRoot();
    Root->setRenderer(&Renderer);
    auto Widget = std::make_unique<TextWidget>();
    Widget->setText("Hello");
    Widget->setFontSize(20.0f);
    TextWidget& Ref = *Widget;
    attach(*Root, std::move(Widget));
    Root->frame();

    CAELUM_CHECK(Ref.measure(MeasureConstraints{}).x() > 0);
    UIDrawList const& List = Root->drawList();
    bool HasGlyphBatch = false;
    for (UIDrawBatch const& Batch : List.Batches)
    {
        if (Batch.Texture.Value != 0)
        {
            HasGlyphBatch = true;
            break;
        }
    }
    CAELUM_CHECK(HasGlyphBatch);   // 字形经图集纹理批次产出
    List.validate();

    FontService::self().shutdown();
}

} // namespace caelum::test
