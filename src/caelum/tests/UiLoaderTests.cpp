// UiLoaderTests.cpp — 表驱动加载执行链验收(B 方案 v2).
//
// 覆盖: 最大格式模板加载 / 未知键前向兼容 / 未知类型降级 / 坏文件 /
// 上限 / 深嵌套 / 插槽字段 / 枚举与复合字段 / 新控件(TextWidget/ImageWidget).

#include "TestUi.hpp"

#include <caelum/ImageWidget.hpp>
#include <caelum/TextWidget.hpp>
#include <caelum/UiLoader.hpp>
#include <caelum/UiWidgetRegistry.hpp>

#include <infra/serde/SerdeJsonEngine.hpp>

#include <cmath>
#include <filesystem>
#include <string>

namespace caelum::test {
namespace {

// 游戏资产路径: 以本 TU 源路径(__FILE__)为锚推导仓库内资产位置, 与检出
// 目录/平台无关(此前硬编码 macOS 绝对路径, Windows/CI 检出必失败).
[[nodiscard]] std::string gameUiAssetPath()
{
    std::filesystem::path const Source(__FILE__);   // src/caelum/tests/UiLoaderTests.cpp
    return (Source.parent_path() / ".." / ".." / "game" / "ui" / "MainMenu.ui.json")
        .lexically_normal().string();
}

// 最大格式模板(与对外 JSON 模板同构; 覆盖全部控件/字段/插槽).
constexpr std::string_view MaximalUiJson = R"({
  "schema": "pictor.ui/1",
  "root": {
    "type": "Canvas", "id": "root",
    "children": [
      {
        "type": "FlexBox", "id": "centerColumn",
        "slot": { "anchors": { "min": [0.5, 0.5], "max": [0.5, 0.5] },
                  "alignment": [0.5, 0.5], "autoSize": true },
        "direction": "column", "mainAxisAlignment": "center",
        "crossAxisAlignment": "stretch", "spacing": 12.0,
        "children": [
          { "type": "TextWidget", "id": "title",
            "slot": { "flexGrow": 0.0, "margin": { "l": 0, "t": 0, "r": 0, "b": 0 } },
            "text": "主菜单", "fontSize": 28.0, "maxWidth": 300.0,
            "color": [1.0, 1.0, 1.0, 1.0] },
          {
            "type": "Button", "id": "btnStart",
            "slot": { "flexGrow": 0.0, "alignSelf": "stretch" },
            "background": [0.20, 0.45, 0.90, 1.0],
            "hover": [0.30, 0.60, 1.00, 1.0],
            "pressed": [0.12, 0.30, 0.65, 1.0],
            "border": [0.0, 0.0, 0.0, 1.0],
            "borderThickness": 1.0, "cornerRadius": 4.0,
            "children": [ { "type": "TextWidget", "text": "开始" } ]
          },
          { "type": "Button", "id": "btnQuit",
            "visibility": "hidden",
            "children": [ { "type": "TextWidget", "text": "退出" } ] }
        ]
      },
      {
        "type": "HBox", "id": "stretchBar",
        "slot": { "anchors": { "min": [0.0, 1.0], "max": [1.0, 1.0] },
                  "offsets": { "start": [24, -24], "end": [-24, -24] },
                  "zOrder": 10 },
        "mainAxisAlignment": "spaceBetween",
        "children": [
          { "type": "ImageWidget", "id": "iconA",
            "slot": { "flexGrow": 1.0, "alignSelf": "center" },
            "fillMode": "center", "sourceUV": [0, 0, 1, 1] }
        ]
      }
    ]
  }
})";

bool Near(float L, float R) {
    return std::fabs(L - R) <= 1e-3f;
}

} // namespace

CAELUM_TEST(RegistryHasAllWidgetTypes)
{
    auto const* Registry = &UiWidgetRegistry::instance();
    CAELUM_CHECK(Registry->find("Canvas") != nullptr);
    CAELUM_CHECK(Registry->find("FlexBox") != nullptr);
    CAELUM_CHECK(Registry->find("HBox") != nullptr);
    CAELUM_CHECK(Registry->find("VBox") != nullptr);
    CAELUM_CHECK(Registry->find("Button") != nullptr);
    CAELUM_CHECK(Registry->find("TextWidget") != nullptr);
    CAELUM_CHECK(Registry->find("ImageWidget") != nullptr);
    CAELUM_CHECK(Registry->find("NoSuchWidget") == nullptr);
    CAELUM_CHECK(Registry->typeCount() >= 7);
}

CAELUM_TEST(LoadMaximalTemplate)
{
    // 经 JSON 引擎解析内联模板 → 中间结果 → 建树.
    infra::SerdeJsonEngine Engine;
    infra::SerdeADT Adt = Engine.parse(std::string(MaximalUiJson));
    auto Result = UiLoader::load(Adt);
    CAELUM_CHECK(Result.has_value());
    if (!Result) {
        return;
    }
    CAELUM_CHECK(Result->Root != nullptr);
    CAELUM_CHECK(Result->Root->childCount() == 2);                    // centerColumn + stretchBar

    // 结构核对: id 寻址 + 类型正确.
    auto* Column = Result->Root->childAt(0);
    CAELUM_CHECK(Column->id() == intern("centerColumn"));
    CAELUM_CHECK(Column->childCount() == 3);                          // title + 2 按钮
    auto* Title = Column->childAt(0);
    auto* TitleText = dynamic_cast<TextWidget*>(Title);
    CAELUM_CHECK(TitleText != nullptr);
    if (TitleText) {
        CAELUM_CHECK(TitleText->text() == "主菜单");
        CAELUM_CHECK(Near(TitleText->fontSize(), 28.0f));
        CAELUM_CHECK(Near(TitleText->maxWidth(), 300.0f));
    }
    auto* Start = Column->childAt(1);
    CAELUM_CHECK(Start->id() == intern("btnStart"));
    CAELUM_CHECK(Start->childCount() == 1);                           // 按钮内容文本
    // 按钮背景色经字段表写入.
    if (auto* Btn = dynamic_cast<Button*>(Start)) {
        CAELUM_CHECK(Btn->backgroundColor() == Color{0.20f, 0.45f, 0.90f, 1.0f});
        CAELUM_CHECK(Near(Btn->cornerRadius(), 4.0f));
    }
    // 隐藏按钮三态可见性.
    auto* Quit = Column->childAt(2);
    CAELUM_CHECK(Quit->visibility() == EVisibility::Hidden);
    // 底部拉伸条: 锚点/偏移/Z 序经插槽表写入.
    auto* Bar = Result->Root->childAt(1);
    CAELUM_CHECK(Bar->id() == intern("stretchBar"));
    auto* BarSlot = Bar->slot() ? Bar->slot()->asPanelSlot() : nullptr;
    CAELUM_CHECK(BarSlot != nullptr);
    CAELUM_CHECK(Bar->childCount() == 1);
    auto* Icon = Bar->childAt(0);
    if (auto* Img = dynamic_cast<ImageWidget*>(Icon)) {
        CAELUM_CHECK(Img->fillMode() == EImageFillMode::Center);
        CAELUM_CHECK(Img->sourceUV() == Rect{0, 0, 1, 1});
    }
    // 告警应为空(模板字段全部合法).
    CAELUM_CHECK(Result->Warnings.empty());
}

CAELUM_TEST(UnknownKeyIsForwardCompatible)
{
    infra::SerdeJsonEngine Engine;
    infra::SerdeADT Adt = Engine.parse(
        R"({"root": {"type": "Button", "futureField": 42, "children": []}})");
    auto Result = UiLoader::load(Adt);
    CAELUM_CHECK(Result.has_value());
    if (!Result) {
        return;
    }
    CAELUM_CHECK(Result->Root != nullptr);
    CAELUM_CHECK(Result->Warnings.size() == 1);   // futureField 告警一次
}

CAELUM_TEST(UnknownTypeDegradesGracefully)
{
    infra::SerdeJsonEngine Engine;
    infra::SerdeADT Adt = Engine.parse(R"({"root": {"type": "Hovercraft"}})");
    auto Result = UiLoader::load(Adt);
    CAELUM_CHECK(!Result.has_value());   // 根类型未知 → 加载失败(带告警路径)
}

CAELUM_TEST(BadJsonFailsCleanly)
{
    infra::SerdeJsonEngine Engine;
    bool Threw = false;
    try {
        (void)Engine.parse("{ not valid json");
    } catch (std::exception const&) {
        Threw = true;
    }
    CAELUM_CHECK(Threw);
}

CAELUM_TEST(NodeLimitIsEnforced)
{
    infra::SerdeJsonEngine Engine;
    std::string Json = R"({"root": {"type": "FlexBox", "children": [)";
    for (int I = 0; I < 8; ++I) {
        Json += R"({"type": "Button", "children": []})";
        Json += (I == 7 ? "" : ",");
    }
    Json += R"(]}})";
    infra::SerdeADT Adt = Engine.parse(Json);
    UiLoadOptions Options;
    Options.MaxNodes = 4;
    auto Result = UiLoader::load(Adt, Options);
    CAELUM_CHECK(Result.has_value());
    if (Result) {
        CAELUM_CHECK(Result->Root->childCount() <= 3);   // 上限触发后跳过其余节点
        CAELUM_CHECK_FALSE(Result->Warnings.empty());
    }
}

CAELUM_TEST(BadFieldValueIsWarnedNotFatal)
{
    infra::SerdeJsonEngine Engine;
    infra::SerdeADT Adt = Engine.parse(
        R"({"root": {"type": "FlexBox", "direction": "sideways", "spacing": -1.0}})");
    auto Result = UiLoader::load(Adt);
    CAELUM_CHECK(Result.has_value());
    if (Result) {
        CAELUM_CHECK(Result->Root != nullptr);          // 仍建树
        CAELUM_CHECK(Result->Warnings.size() == 2);     // 枚举名 + 非法间距各一告警
    }
}

CAELUM_TEST(TextWidgetMeasuresWithoutFontService)
{
    auto Root = makeRoot();
    auto Text = std::make_unique<TextWidget>();
    Text->setText("hello ui");
    Text->setFontSize(20.0f);
    TextWidget& Ref = *Text;
    attach(*Root, std::move(Text));
    Root->frame();
    const Vec2f Size = Ref.measure(MeasureConstraints{});
    CAELUM_CHECK(Size.x() > 0 && Size.y() > 0);   // 服务未初始化: 降级等宽度量
    CAELUM_CHECK(Ref.maxWidth() == 0.0f);
}

CAELUM_TEST(ImageWidgetMeasuresAndPaints)
{
    auto Root = makeRoot();
    auto Img = std::make_shared<Image>(4, 4);
    Img->clear(Color{1, 0, 0, 1});
    auto Widget = std::make_unique<ImageWidget>(Img);
    ImageWidget& Ref = *Widget;
    attach(*Root, std::move(Widget));
    Root->frame();
    CAELUM_CHECK(Ref.measure(MeasureConstraints{}) == Vec2f{4, 4});   // 自动尺寸 = 图片大小
    CAELUM_CHECK_FALSE(Root->drawList().Batches.empty());             // 绘制产出批次
    Root->drawList().validate();
}

// 游戏资产(MainMenu.ui.json, 能力演示)经加载器端到端验收; 路径为本机仓库
// 绝对路径(测试随仓库运行, 顺带守护 JSON 资产与 schema 同步).
CAELUM_TEST(GameUiAssetLoadsCleanly)
{
    auto Loaded = UiLoader::loadFile(gameUiAssetPath());
    CAELUM_CHECK(Loaded.has_value());
    if (!Loaded) {
        return;
    }
    CAELUM_CHECK(Loaded->Warnings.empty());          // 能力演示资产须零告警(字段/插槽全部合法)
    CAELUM_CHECK(Loaded->Root->childCount() == 6);   // 面板x3/图标/徽标/照片
    auto* CapPanel = Loaded->Root->childAt(0);
    CAELUM_CHECK(CapPanel->id() == intern("capabilityPanel"));
    CAELUM_CHECK(CapPanel->childCount() == 1);        // Panel 单子 = 能力清单 FlexBox
    auto* Badge = Loaded->Root->childAt(3);
    CAELUM_CHECK(Badge->id() == intern("badge"));
    CAELUM_CHECK(Near(Badge->renderTransform().Rotation, 0.35f));   // JSON 初始旋转变换
    CAELUM_CHECK(Near(Badge->opacity(), 1.0f));
}

// 回归: 插槽字段必须在挂接后应用(挂接前 slot() 不存在 → 字段全丢, 布局塌成 0,
// 裁剪退化零面积 → 全部片元被 discard). 见 UiLoader.cpp buildNode 注释.
CAELUM_TEST(LoaderAppliesSlotFieldsAfterAttach)
{
    auto Loaded = UiLoader::loadFile(gameUiAssetPath());
    CAELUM_CHECK(Loaded.has_value());
    if (!Loaded) {
        return;
    }
    auto* Tree = Loaded->Root.get();
    auto* CapPanel = dynamic_cast<caelum::ui::CanvasSlot*>(Tree->childAt(0)->slot());
    CAELUM_CHECK(CapPanel != nullptr);
    if (CapPanel) {
        CAELUM_CHECK(CapPanel->position() == Vec2f{24.0f, 264.0f});  // 让位给控制窗口
        CAELUM_CHECK(CapPanel->isAutosize());
    }
    auto* Badge = dynamic_cast<caelum::ui::CanvasSlot*>(Tree->childAt(3)->slot());
    CAELUM_CHECK(Badge != nullptr);
    if (Badge) {
        auto A = Badge->anchors();
        CAELUM_CHECK(Near(A.Min.x(), 0.10f) && Near(A.Min.y(), 0.5f));
        CAELUM_CHECK(Near(A.Max.x(), 0.10f) && Near(A.Max.y(), 0.5f));
    }

    // 挂接 + 1280x720 布局: 尺寸非零, 裁剪无零面积.
    auto Root = makeRoot(1280.0f, 720.0f);
    caelum::ui::CanvasSlot& RootSlot = Root->addChildToCanvas(std::move(Loaded->Root));
    RootSlot.setAnchors({0.0f, 0.0f}, {1.0f, 1.0f});
    RootSlot.setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});
    Root->frame();
    auto* TreeWidget = Root->childAt(0);
    CAELUM_CHECK(TreeWidget != nullptr);
    if (TreeWidget) {
        auto* Panel = TreeWidget->childAt(0);
        CAELUM_CHECK(Panel != nullptr);
        if (Panel) {
            CAELUM_CHECK(Panel->bounds().W > 0 && Panel->bounds().H > 0);   // 布局不再塌成 0
            CAELUM_CHECK(Near(Panel->bounds().X, 24.0f) && Near(Panel->bounds().Y, 264.0f));
        }
    }
    for (auto const& B : Root->drawList().Batches) {
        if (B.Clip) {
            CAELUM_CHECK(B.Clip->W > 0 && B.Clip->H > 0);
        }
    }
}

// 回归: 分段缓存必须只包住控件自身 onPaint(子级 beginSegment 不能清空父级分段).
// 旧行为: 带子级的控件(按钮 + 文本子)从第 2 帧起自身绘制(背景)从缓存重发射中消失.
CAELUM_TEST(CachedPaintSurvivesChildRepaint)
{
    auto Loaded = UiLoader::loadFile(gameUiAssetPath());
    CAELUM_CHECK(Loaded.has_value());
    if (!Loaded) {
        return;
    }
    auto Root = makeRoot(1280.0f, 720.0f);
    caelum::ui::CanvasSlot& RootSlot = Root->addChildToCanvas(std::move(Loaded->Root));
    RootSlot.setAnchors({0.0f, 0.0f}, {1.0f, 1.0f});
    RootSlot.setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});
    auto countUntextured = [&] {
        size_t N = 0;
        for (auto const& B : Root->drawList().Batches) {
            if (B.Texture.Value == 0) {
                ++N;
            }
        }
        return N;
    };
    Root->tick(1.0f / 60);
    Root->frame();
    size_t const Initial = countUntextured();
    CAELUM_CHECK(Initial >= 8);   // 8 个按钮背景(叶插槽文本子级也计入? 不, 仅按钮)

    // 只改一个文本子控件 → 触发整树重绘; 按钮未脏, 须靠缓存重发射保留.
    if (auto* T = dynamic_cast<TextWidget*>(Root->findById(intern("title")))) {
        T->setText("changed");
    }
    Root->tick(1.0f / 60);
    Root->frame();
    CAELUM_CHECK(countUntextured() == Initial);
}

} // namespace caelum::test
