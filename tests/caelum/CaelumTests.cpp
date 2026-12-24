// CaelumTests.cpp — 多窗口管理 / 焦点 / 窗口路由框架测试(补充方案 §1-§4).
//
// 覆盖: 事件名反射约定 / 窗口文件加载 / 生命周期与 on_close 否决 /
// Singleton·Reuse / Z 序三元组 / 级联关闭 / 独占最小化恢复 / 路由匹配
// 历史深链 / 音频仲裁 / 总线 topic 与定向投递 / 快捷键 / 清单与启动 /
// 控件级 JSON 事件 / 激活策略 / 跨窗口指针路由与窗口拖动 / 布局缓存。

#include "TestHarness.hpp"

#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/CanvasPanel.hpp>
#include <caelum/Root.hpp>
#include <caelum/UIApplication.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/UILoader.hpp>
#include <caelum/UIManifest.hpp>
#include <caelum/UIMediaRouter.hpp>
#include <caelum/UIRouter.hpp>
#include <caelum/UIShortcut.hpp>
#include <caelum/UIWindowBus.hpp>
#include <caelum/UIWindowLoader.hpp>
#include <caelum/UIWindowManager.hpp>
#include <caelum/widgets/Panel.hpp>

#include <infra/serde/SerdeJsonEngine.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

using namespace caelum::ui;
using caelum::Delegate;
using caelum::intern;

namespace {

infra::SerdeADT parseJson(std::string_view Text)
{
    infra::SerdeJsonEngine Engine;
    return Engine.parse(std::string(Text));
}

// 写临时 json 文件(测试工作目录 = bin), 返回路径.
std::string writeTempFile(std::string_view Name, std::string_view Content)
{
    std::string const Path(Name);
    std::ofstream File(Path, std::ios::binary);
    File << Content;
    return Path;
}

void removeTempFile(std::string_view Path)
{
    std::error_code Error;
    std::filesystem::remove(std::string(Path), Error);
}

// 极简窗口文件模板.
std::string windowJson(std::string_view Key, std::string_view ExtraSchema = {},
                       std::string_view ExtraRoot = {})
{
    return std::string(R"({ "version": 1, "schema": { "title": "Win", "key": ")") +
           std::string(Key) + R"(" )" + std::string(ExtraSchema) + R"( },
      "root": { "type": "CanvasPanel", "id": "root" )" + std::string(ExtraRoot) + R"( } })";
}

} // namespace

// ============================ 反射约定(名字串 ↔ 枚举) ========================

TEST_CASE(WindowEventNamesMatchJson)
{
    constexpr std::string_view Names[] = {
        "on-open", "on-close", "on-show", "on-hide", "on-minimize", "on-maximize",
        "on-restore", "on-focus", "on-blur", "on-resize", "on-move", "on-drop-file",
        "on-fullscreen-change", "on-audio-focus-gain", "on-audio-focus-loss", "on-destroy"};
    for (std::string_view Name : Names)
    {
        auto Event = windowEventFromName(Name);
        REQUIRE(Event.has_value());
        CHECK_EQ(windowEventName(*Event), Name);
    }
    CHECK(!windowEventFromName("on_nothing").has_value());
    CHECK(windowEventName(EWindowEvent::Close) == "on-close");
    // 旧 snake_case 键保留兼容(别名).
    CHECK(windowEventFromName("on_close").has_value());
}

TEST_CASE(WidgetEventNamesMatchJson)
{
    constexpr std::string_view Names[] = {
        "on-click", "on-double-click", "on-pressed", "on-up",
        "on-hover-enter", "on-hover-leave", "on-focus", "on-blur"};
    for (std::string_view Name : Names)
    {
        auto Event = widgetEventFromName(Name);
        REQUIRE(Event.has_value());
        CHECK_EQ(widgetEventName(*Event), Name);
    }
    CHECK(!widgetEventFromName("on_tap").has_value());
    // 旧 snake_case 键保留兼容(别名).
    CHECK(widgetEventFromName("on_click").has_value());
}

// ============================ 窗口文件加载 ===================================

TEST_CASE(WindowLoaderParsesSchemaAndRoot)
{
    auto Adt = parseJson(R"({
      "version": 1,
      "schema": {
        "title": "Settings", "key": "settings", "size": [1920, 1080],
        "position": [10, 20], "window_type": "Dialog", "zorder": 7,
        "always_on_top": true, "focus_policy": "Hover",
        "activation_policy": "Never", "children_layout": "TilingHorizontalLeft",
        "audio": { "bus": "music", "policy": "Exclusive", "duck_volume": 0.5, "priority": 3 },
        "tags": ["tool", "settings"], "child_windows": ["child.ui"],
        "events": { "on_close": "settings_close", "on_audio_focus_loss": "settings_loss" },
        "visible": false, "monitor": 1, "lifetime": "Transient"
      },
      "root": { "type": "Canvas", "id": "main", "children": [
        { "type": "Button", "id": "ok", "focusable": true, "tooltip": "确认",
          "acceptEvents": true,
          "events": { "on_click": "ok_click" },
          "slot": { "position": [0, 0], "size": [100, 40] } }
      ]}
    })");
    auto Loaded = UIWindowLoader::load(Adt);
    REQUIRE(Loaded.has_value());
    CHECK_EQ(Loaded->Schema.Title, "Settings");
    CHECK_EQ(Loaded->Schema.Key, "settings");
    CHECK(Loaded->Schema.WindowType == EWindowType::Dialog);
    CHECK_EQ(Loaded->Schema.Zorder, 7);
    CHECK(Loaded->Schema.AlwaysOnTop);
    CHECK(Loaded->Schema.FocusPolicy == EFocusPolicy::Hover);
    CHECK(Loaded->Schema.ActivationPolicy == EActivationPolicy::Never);
    CHECK(Loaded->Schema.ChildrenLayout == EChildrenLayout::TilingHorizontalLeft);
    CHECK_EQ(Loaded->Schema.Audio.Bus, "music");
    CHECK(Loaded->Schema.Audio.Policy == EAudioPolicy::Exclusive);
    CHECK_EQ(Loaded->Schema.Audio.Priority, 3);
    CHECK_EQ(Loaded->Schema.Tags.size(), 2u);
    CHECK_EQ(Loaded->Schema.ChildWindows.size(), 1u);
    CHECK(!Loaded->Schema.Visible);
    CHECK_EQ(Loaded->Schema.Monitor, 1);
    CHECK(Loaded->Schema.Lifetime == EWindowLifetime::Transient);
    // 事件处理器 id 经驻留句柄与注册表一致(反射调用).
    CHECK_EQ(Loaded->Schema.EventHandlers[static_cast<size_t>(EWindowEvent::Close)],
             intern("settings_close"));
    // 控件树与控件级 events.
    REQUIRE(Loaded->Root != nullptr);
    Widget* Ok = Loaded->Root->findById(intern("ok"));
    REQUIRE(Ok != nullptr);
    CHECK_EQ(Ok->widgetHandler(EWidgetEvent::Click), intern("ok_click"));
    CHECK_EQ(Ok->tooltip(), intern("确认"));
    CHECK(Ok->isFocusable());
}

TEST_CASE(WindowLoaderUnknownEnumDegradesWithWarning)
{
    auto Adt = parseJson(R"({
      "version": 1,
      "schema": { "title": "Bad", "window_type": "NoSuchType" },
      "root": { "type": "Canvas" }
    })");
    auto Loaded = UIWindowLoader::load(Adt);
    REQUIRE(Loaded.has_value());
    CHECK(Loaded->Schema.WindowType == EWindowType::Normal);   // 缺省兜底
    bool HasWarning = false;
    for (std::string const& Warning : Loaded->Warnings)
    {
        if (Warning.find("window_type") != std::string::npos)
        {
            HasWarning = true;
        }
    }
    CHECK(HasWarning);
}

// ============================ 多窗口管理 =====================================

TEST_CASE(WindowOpenCloseLifecycleWithVeto)
{
    std::string const Path = writeTempFile(
        "caelum_test_life.ui",
        windowJson("life_win",
                   R"(, "events": { "on_open": "life_open", "on_close": "life_close",
                       "on_destroy": "life_destroy" })"));
    UIWindowManager Manager;
    UIHandlerRegistry& Handlers = UIHandlerRegistry::instance();
    int32_t OpenCount = 0, CloseCount = 0, DestroyCount = 0;
    Handlers.registerWindowHandler("life_open", [&](UIWindow&, EWindowEvent Event) {
        if (Event == EWindowEvent::Open) ++OpenCount;
        return true;
    });
    Handlers.registerWindowHandler("life_close", [&](UIWindow&, EWindowEvent) {
        ++CloseCount;
        return CloseCount > 1;   // 第一次否决, 第二次放行
    });
    Handlers.registerWindowHandler("life_destroy", [&](UIWindow&, EWindowEvent) {
        ++DestroyCount;
        return true;
    });

    auto Opened = Manager.open(Path);
    REQUIRE(Opened.has_value());
    UIWindow* Window = *Opened;
    CHECK(Window->isShown());
    CHECK_EQ(OpenCount, 1);

    // on_close 否决: 关闭中止, 状态回到 Shown.
    CHECK(!Manager.close(*Window));
    CHECK(Window->isShown());
    CHECK_EQ(CloseCount, 1);

    // 放行: 关闭成功, on_destroy 触发, 注册表即时摘除.
    CHECK(Manager.close(*Window));
    CHECK_EQ(CloseCount, 2);
    CHECK_EQ(DestroyCount, 1);
    CHECK(Manager.find("life_win") == nullptr);
    Manager.flushDestroyed();
    removeTempFile(Path);
}

TEST_CASE(SingletonAndReuseOpenModes)
{
    std::string const Path = writeTempFile(
        "caelum_test_mode.ui", windowJson("mode_win", R"(, "open_mode_default": "Singleton")"));
    UIWindowManager Manager;
    auto First = Manager.open(Path);
    REQUIRE(First.has_value());
    // 缺省模式 = Singleton: 第二次打开聚焦已有实例.
    auto Second = Manager.open(Path);
    REQUIRE(Second.has_value());
    CHECK_EQ(*First, *Second);
    CHECK_EQ(Manager.windowCount(), 1u);

    // Reuse: 隐藏后复用同一实例.
    Manager.hide(**Second);
    UIOpenOptions ReuseOptions;
    ReuseOptions.Mode = EOpenMode::Reuse;
    auto Third = Manager.open(Path, ReuseOptions);
    REQUIRE(Third.has_value());
    CHECK_EQ(*First, *Third);
    CHECK((*Third)->isShown());

    // New: 新建第二实例.
    UIOpenOptions NewOptions;
    NewOptions.Mode = EOpenMode::New;
    auto Fourth = Manager.open(Path, NewOptions);
    REQUIRE(Fourth.has_value());
    CHECK(*Fourth != *First);
    CHECK_EQ((*Fourth)->instance(), 1u);
    CHECK_EQ(Manager.windowCount(), 2u);
    removeTempFile(Path);
}

TEST_CASE(ZOrderTripleOrdersWindows)
{
    std::string const PathA = writeTempFile("caelum_test_za.ui",
        windowJson("za", R"(, "zorder": 1, "position": [0, 0], "size": [100, 100])"));
    std::string const PathB = writeTempFile("caelum_test_zb.ui",
        windowJson("zb", R"(, "zorder": 9, "position": [0, 0], "size": [100, 100])"));
    std::string const PathC = writeTempFile("caelum_test_zc.ui",
        windowJson("zc", R"(, "zorder": 1, "always_on_top": true, "position": [0, 0], "size": [100, 100])"));
    UIWindowManager Manager;
    REQUIRE(Manager.open(PathA));
    REQUIRE(Manager.open(PathB));
    REQUIRE(Manager.open(PathC));
    std::vector<UIWindow*> const Ordered = Manager.orderedWindows();
    REQUIRE(Ordered.size() == 3u);
    CHECK_EQ(std::string(Ordered[0]->key()), "zc");   // Top 层最高
    CHECK_EQ(std::string(Ordered[1]->key()), "zb");   // zorder 9 > 1
    CHECK_EQ(std::string(Ordered[2]->key()), "za");
    removeTempFile(PathA);
    removeTempFile(PathB);
    removeTempFile(PathC);
}

TEST_CASE(DeclaredChildAndOwnedCascadeOnOpen)
{
    std::string const ChildPath = writeTempFile("caelum_test_child.ui",
        windowJson("child_win", R"(, "zorder": 50)"));
    std::string const OwnedPath = writeTempFile("caelum_test_owned.ui",
        windowJson("owned_win", R"(, "zorder": 99)"));
    std::string const ParentPath = writeTempFile("caelum_test_parent.ui",
        windowJson("parent_win",
                   R"(, "zorder": 5, "position": [100, 100], "child_default_position": [20, 30],
                        "owned_default_position": [40, 50],
                        "child_windows": ["caelum_test_child.ui"],
                        "owned_windows": ["caelum_test_owned.ui"])"));
    UIWindowManager Manager;
    auto Opened = Manager.open(ParentPath);
    REQUIRE(Opened.has_value());
    UIWindow* Parent = *Opened;
    CHECK_EQ(Parent->childWindows().size(), 1u);
    CHECK_EQ(Parent->ownedWindows().size(), 1u);

    UIWindow* Child = Parent->childWindows()[0];
    CHECK(Child->parentWindow() == Parent);
    // 子窗口默认位置 = 父位置 + child_default_position(§1.5).
    CHECK(Child->position().x() == 120.0f);
    CHECK(Child->position().y() == 130.0f);

    UIWindow* Owned = Parent->ownedWindows()[0];
    // 被持有窗口 zorder 强制 = 持有者 + 1(§1.4).
    CHECK_EQ(Owned->zorder(), Parent->zorder() + 1);

    // 关闭父窗口: 子窗口级联关闭、持有窗口强制销毁.
    CHECK(Manager.close(*Parent));
    Manager.flushDestroyed();
    CHECK(Manager.find("child_win") == nullptr);
    CHECK(Manager.find("owned_win") == nullptr);
    removeTempFile(ParentPath);
    removeTempFile(ChildPath);
    removeTempFile(OwnedPath);
}

TEST_CASE(CascadeCloseOrderIsChildThenParent)
{
    std::string const ChildPath = writeTempFile("caelum_test_cc_child.ui",
        windowJson("cc_child", R"(, "events": { "on_destroy": "cc_child_destroy" })"));
    std::string const ParentPath = writeTempFile("caelum_test_cc_parent.ui",
        windowJson("cc_parent",
                   R"(, "child_windows": ["caelum_test_cc_child.ui"],
                        "events": { "on_destroy": "cc_parent_destroy" })"));
    UIWindowManager Manager;
    std::vector<std::string> DestroyOrder;
    UIHandlerRegistry::instance().registerWindowHandler(
        "cc_child_destroy", [&](UIWindow&, EWindowEvent) {
            DestroyOrder.push_back("child");
            return true;
        });
    UIHandlerRegistry::instance().registerWindowHandler(
        "cc_parent_destroy", [&](UIWindow&, EWindowEvent) {
            DestroyOrder.push_back("parent");
            return true;
        });
    auto Opened = Manager.open(ParentPath);
    REQUIRE(Opened.has_value());
    CHECK(Manager.close(**Opened));
    REQUIRE(DestroyOrder.size() == 2u);
    CHECK_EQ(DestroyOrder[0], "child");    // §1.5: 子先于父
    CHECK_EQ(DestroyOrder[1], "parent");
    Manager.flushDestroyed();
    removeTempFile(ParentPath);
    removeTempFile(ChildPath);
}

TEST_CASE(ExclusiveWindowMinimizesAndRestores)
{
    std::string const NormalPath = writeTempFile("caelum_test_norm.ui",
        windowJson("norm_win", R"(, "position": [0, 0], "size": [100, 100])"));
    std::string const ExclusivePath = writeTempFile("caelum_test_excl.ui",
        windowJson("excl_win", R"(, "exclusive": true, "position": [0, 0], "size": [100, 100])"));
    UIWindowManager Manager;
    auto Normal = Manager.open(NormalPath);
    REQUIRE(Normal.has_value());
    CHECK((*Normal)->isShown());
    auto Exclusive = Manager.open(ExclusivePath);
    REQUIRE(Exclusive.has_value());
    // 独占窗口显示 → 其余 Normal 层窗口被最小化(§1.4).
    CHECK(!(*Normal)->isShown());
    CHECK((*Normal)->state() == EWindowState::Minimized);
    // 关闭独占窗口 → 恢复.
    CHECK(Manager.close(**Exclusive));
    CHECK((*Normal)->isShown());
    removeTempFile(NormalPath);
    removeTempFile(ExclusivePath);
}

TEST_CASE(LayoutCacheRestoresGeometry)
{
    std::string const Path = writeTempFile("caelum_test_geom.ui",
        windowJson("geom_win", R"(, "restore_geometry": true, "layout_profile": "default",
                     "position": [0, 0], "size": [100, 100])"));
    UIWindowManager Manager;
    auto Opened = Manager.open(Path);
    REQUIRE(Opened.has_value());
    Manager.moveWindow(**Opened, {123.0f, 456.0f});
    CHECK(Manager.close(**Opened));
    Manager.flushDestroyed();
    // 重开: 几何缓存恢复位置(§1.8).
    auto Reopened = Manager.open(Path);
    REQUIRE(Reopened.has_value());
    CHECK((*Reopened)->position().x() == 123.0f);
    CHECK((*Reopened)->position().y() == 456.0f);
    removeTempFile(Path);
}

// ============================ 焦点: 激活策略 =================================

TEST_CASE(ActivationPolicyConstraints)
{
    std::string const PathNever = writeTempFile("caelum_test_actn.ui",
        windowJson("act_never", R"(, "activation_policy": "Never")"));
    std::string const PathAuto = writeTempFile("caelum_test_acta.ui",
        windowJson("act_auto", R"(, "activation_policy": "Auto")"));
    std::string const PathAlways = writeTempFile("caelum_test_acty.ui",
        windowJson("act_always", R"(, "activation_policy": "Always", "zorder": 5)"));
    UIApplication App;
    auto Never = App.windows().open(PathNever);
    auto Auto = App.windows().open(PathAuto);
    auto Always = App.windows().open(PathAlways);
    REQUIRE(Never.has_value());
    REQUIRE(Auto.has_value());
    REQUIRE(Always.has_value());

    // Never: 程序化请求被拒; 用户手势放行(§2.2).
    CHECK(!App.requestActivation(**Never, /*UserGesture*/ false));
    CHECK(App.requestActivation(**Never, /*UserGesture*/ true));
    App.frame();
    CHECK(App.activeWindow() == *Never);

    // Auto: 已有活跃窗口时程序化请求被拒.
    CHECK(!App.requestActivation(**Auto, /*UserGesture*/ false));

    // 同帧多请求: Always(高 zorder)胜出(§2.2 仲裁).
    App.requestActivation(**Auto, /*UserGesture*/ true);
    App.requestActivation(**Always, /*UserGesture*/ false);
    App.frame();
    CHECK(App.activeWindow() == *Always);

    // Never 窗口失焦(被 Always 替换).
    CHECK(!(*Never)->isActive());
    CHECK((*Always)->isActive());
    removeTempFile(PathNever);
    removeTempFile(PathAuto);
    removeTempFile(PathAlways);
}

TEST_CASE(TransientWindowClosesOnFocusLoss)
{
    std::string const TransientPath = writeTempFile("caelum_test_trans.ui",
        windowJson("trans_win", R"(, "lifetime": "Transient")"));
    std::string const NormalPath = writeTempFile("caelum_test_trans_n.ui",
        windowJson("trans_norm"));
    UIApplication App;
    auto Transient = App.windows().open(TransientPath);
    auto Normal = App.windows().open(NormalPath);
    REQUIRE(Transient.has_value());
    REQUIRE(Normal.has_value());
    App.requestActivation(**Transient, /*UserGesture*/ true);
    App.frame();
    CHECK(App.activeWindow() == *Transient);
    // 激活转移到别的窗口 → transient 自动关闭(§1.1).
    App.requestActivation(**Normal, /*UserGesture*/ true);
    App.frame();
    App.frame();   // flush 延迟销毁
    CHECK(App.windows().find("trans_win") == nullptr);
    removeTempFile(TransientPath);
    removeTempFile(NormalPath);
}

// ============================ 路由 ===========================================

TEST_CASE(RouterMatchesNavigatesAndKeepsHistory)
{
    std::string const Path = writeTempFile("caelum_test_route.ui", windowJson("route_win"));
    UIApplication App;
    UIRouteDesc Desc;
    Desc.Path = "/settings/:tab";
    Desc.Window = Path;
    Desc.Mode = EOpenMode::Reuse;
    Desc.Params = {{"tab", "{tab}"}};
    REQUIRE(App.router().registerRoute(Desc));

    CHECK(App.router().navigate("/settings/audio"));
    UIWindow* Window = App.windows().find("route_win");
    REQUIRE(Window != nullptr);
    CHECK_EQ(Window->params().at("tab"), "audio");
    CHECK_EQ(Window->routePath(), "/settings/audio");
    CHECK_EQ(App.router().historyDepth(), 1u);

    // 第二条历史(Reuse 复用隐藏实例).
    App.windows().hide(*Window);
    CHECK(App.router().navigate("/settings/eq"));
    CHECK_EQ(Window->params().at("tab"), "eq");
    CHECK_EQ(App.router().historyDepth(), 2u);

    // 历史回退: 恢复第一条(参数与路径一并恢复).
    App.windows().hide(*Window);
    CHECK(App.router().back());
    CHECK(App.windows().find("route_win") == Window);   // 复用, 不新建
    CHECK(Window->isShown());
    CHECK_EQ(Window->params().at("tab"), "audio");
    CHECK_EQ(Window->routePath(), "/settings/audio");
    CHECK(App.router().canForward());

    // 前进: 回到第二条.
    App.windows().hide(*Window);
    CHECK(App.router().forward());
    CHECK_EQ(Window->params().at("tab"), "eq");

    // 深链: 查询参数覆盖路由变量(§3.1); Reuse 复用隐藏实例.
    App.windows().hide(*Window);
    CHECK(App.router().navigateDeepLink("caelum://settings/eq?tab=override"));
    CHECK(App.windows().find("route_win") == Window);
    CHECK(Window->isShown());
    CHECK_EQ(Window->params().at("tab"), "override");
    removeTempFile(Path);
}

TEST_CASE(RouterLiteralBeatsParamPattern)
{
    std::string const Path = writeTempFile("caelum_test_route2.ui", windowJson("route_win2"));
    UIApplication App;
    UIRouteDesc ParamDesc;
    ParamDesc.Path = "/settings/:tab";
    ParamDesc.Window = Path;
    ParamDesc.Params = {{"tab", "{tab}"}};
    REQUIRE(App.router().registerRoute(ParamDesc));
    UIRouteDesc LiteralDesc;
    LiteralDesc.Path = "/settings/audio";
    LiteralDesc.Window = Path;
    LiteralDesc.Params = {{"tab", "literal"}};
    REQUIRE(App.router().registerRoute(LiteralDesc));
    CHECK(App.router().navigate("/settings/audio"));
    UIWindow* Window = App.windows().find("route_win2");
    REQUIRE(Window != nullptr);
    // 最长前缀优先: 字面段评分高于参数段(§3.1).
    CHECK_EQ(Window->params().at("tab"), "literal");
    removeTempFile(Path);
}

// ============================ 媒体路由 =======================================

TEST_CASE(AudioBusArbitrationDucksAndSuspends)
{
    UIMediaRouter Media;
    std::string Error;
    REQUIRE(Media.addBus({"master", "", 1.0f}, &Error));
    REQUIRE(Media.addBus({"music", "master", 0.5f}, &Error));
    CHECK(Media.busVolume("music") == 0.5f);

    UIWindowSchema SchemaA;
    SchemaA.Audio.Bus = "music";
    SchemaA.Audio.Policy = EAudioPolicy::Auto;
    SchemaA.Audio.DuckVolume = 0.25f;
    UIWindow A(SchemaA, "a", 0);

    UIWindowSchema SchemaB;
    SchemaB.Audio.Bus = "music";
    SchemaB.Audio.Policy = EAudioPolicy::DuckOthers;
    UIWindow B(SchemaB, "b", 0);

    UIWindowSchema SchemaC;
    SchemaC.Audio.Bus = "music";
    SchemaC.Audio.Policy = EAudioPolicy::Exclusive;
    SchemaC.Audio.Priority = 2;
    UIWindow C(SchemaC, "c", 0);

    CHECK(Media.beginAudio(A));
    CHECK(Media.volumeFor(A) == 0.5f);
    // DuckOthers 出现 → Auto 源被 duck(§3.4).
    CHECK(Media.beginAudio(B));
    CHECK(Media.isDucked(A));
    CHECK(Media.volumeFor(A) == 0.5f * 0.25f);
    CHECK(!Media.isDucked(B));
    // Exclusive 胜出 → DuckOthers 源也被 duck.
    CHECK(Media.beginAudio(C));
    CHECK(Media.audioFocus() == &C);
    CHECK(Media.isDucked(B));
    CHECK(!Media.isDucked(C));
    CHECK(Media.volumeFor(C) == 0.5f);
}

TEST_CASE(ExclusiveLoserSuspendsAndHandlerVetoes)
{
    UIMediaRouter Media;
    Media.addBus({"master", "", 1.0f});
    UIWindowSchema SchemaWinner;
    SchemaWinner.Audio.Policy = EAudioPolicy::Exclusive;
    SchemaWinner.Audio.Priority = 10;
    UIWindow Winner(SchemaWinner, "winner", 0);

    UIWindowSchema SchemaLoser;
    SchemaLoser.Audio.Policy = EAudioPolicy::Exclusive;
    SchemaLoser.Audio.Priority = 1;
    SchemaLoser.setEventHandler(EWindowEvent::AudioFocusLoss, intern("loser_loss"));
    UIWindow Loser(SchemaLoser, "loser", 0);

    int32_t LossCount = 0;
    bool Veto = false;
    UIHandlerRegistry::instance().registerWindowHandler(
        "loser_loss", [&](UIWindow&, EWindowEvent) {
            ++LossCount;
            return !Veto;   // 返回 false = 阻止默认暂停
        });

    CHECK(Media.beginAudio(Loser));
    CHECK(Media.beginAudio(Winner));
    CHECK_EQ(LossCount, 1);
    CHECK(Media.isSuspended(Loser));       // 默认暂停
    CHECK_EQ(Media.volumeFor(Loser), 0.0f);

    Media.endAudio(Winner);
    CHECK(!Media.isSuspended(Loser));      // 压制解除后恢复

    // 处理器否决: 不暂停.
    Veto = true;
    CHECK(Media.beginAudio(Winner));
    CHECK_EQ(LossCount, 2);
    CHECK(!Media.isSuspended(Loser));
    CHECK(Media.volumeFor(Loser) > 0.0f);
}

TEST_CASE(FullscreenGroupIsExclusive)
{
    UIMediaRouter Media;
    UIWindowSchema SchemaA;
    SchemaA.setEventHandler(EWindowEvent::FullscreenChange, intern("fa_fs"));
    UIWindow A(SchemaA, "fa", 0);
    UIWindow B({}, "fb", 0);
    int32_t ExitCount = 0;
    UIHandlerRegistry::instance().registerWindowHandler(
        "fa_fs", [&](UIWindow&, EWindowEvent) {
            ++ExitCount;
            return true;
        });
    REQUIRE(Media.requestFullscreen(A));   // A 进入全屏: 状态变化事件 ×1
    CHECK(Media.fullscreenOf("") == &A);
    REQUIRE(Media.requestFullscreen(B));   // 同组互斥: A 退出(§3.4), 事件 ×2
    CHECK(Media.fullscreenOf("") == &B);
    CHECK_EQ(ExitCount, 2);                // A 的进入 + 退出各触发一次
}

// ============================ 窗口总线 =======================================

TEST_CASE(BusPublishesTopicsAndTargetedSend)
{
    UIApplication App;
    int32_t Received = 0;
    std::string LastTopic, LastPayload;
    Delegate<void(UIBusMessage const&)> Handler;
    Handler.subscribe([&](UIBusMessage const& Message) {
        ++Received;
        LastTopic = Message.Topic;
        LastPayload = Message.Payload;
    });
    App.bus().subscribe("custom.topic", std::move(Handler));
    App.bus().publish("custom.topic", "hello");
    CHECK_EQ(Received, 1);
    CHECK_EQ(LastTopic, "custom.topic");
    CHECK_EQ(LastPayload, "hello");

    // 内置 topic: 窗口打开发布 window.opened(§3.3).
    int32_t OpenedCount = 0;
    Delegate<void(UIBusMessage const&)> OpenedHandler;
    OpenedHandler.subscribe([&](UIBusMessage const& Message) {
        if (Message.Topic == "window.opened") ++OpenedCount;
    });
    App.bus().subscribe("window.opened", std::move(OpenedHandler));
    std::string const PathA = writeTempFile("caelum_test_bus_a.ui",
        windowJson("bus_a", R"(, "group": "g1", "tags": ["tagX"])"));
    std::string const PathB = writeTempFile("caelum_test_bus_b.ui",
        windowJson("bus_b", R"(, "group": "g2")"));
    auto A = App.windows().open(PathA);
    auto B = App.windows().open(PathB);
    REQUIRE(A.has_value());
    REQUIRE(B.has_value());
    CHECK_EQ(OpenedCount, 2);

    int32_t AMessages = 0, BMessages = 0;
    (*A)->OnMessage.subscribe([&](UIBusMessage const&) { ++AMessages; });
    (*B)->OnMessage.subscribe([&](UIBusMessage const&) { ++BMessages; });

    // 定向: key / group / tag / broadcast(§3.3).
    App.sendBusTarget({UIBusTarget::EKind::Key, "bus_a"}, {"t", "key", nullptr});
    CHECK_EQ(AMessages, 1);
    CHECK_EQ(BMessages, 0);
    App.sendBusTarget({UIBusTarget::EKind::Group, "g2"}, {"t", "group", nullptr});
    CHECK_EQ(BMessages, 1);
    App.sendBusTarget({UIBusTarget::EKind::Tag, "tagX"}, {"t", "tag", nullptr});
    CHECK_EQ(AMessages, 2);
    App.sendBusTarget({UIBusTarget::EKind::Broadcast, ""}, {"t", "all", nullptr});
    CHECK_EQ(AMessages, 3);
    CHECK_EQ(BMessages, 2);
    removeTempFile(PathA);
    removeTempFile(PathB);
}

// ============================ 快捷键 =========================================

TEST_CASE(ShortcutParseAndScopePriority)
{
    EKey Key = EKey::None;
    EKeyModifier Modifiers = EKeyModifier::None;
    REQUIRE(parseShortcutKeys("Ctrl+Shift+O", Key, Modifiers));
    CHECK(Key == EKey::O);
    CHECK(hasModifier(Modifiers, EKeyModifier::Control));
    CHECK(hasModifier(Modifiers, EKeyModifier::Shift));
    CHECK(!parseShortcutKeys("Ctrl++", Key, Modifiers));
    CHECK(!parseShortcutKeys("Ctrl+", Key, Modifiers));

    UIShortcutManager Manager;
    std::string Error;
    UIShortcutDesc Desc{"Ctrl+O", EShortcutScope::Workspace, "file.open", "", "", false};
    REQUIRE(Manager.addShortcut(Desc, &Error));
    CHECK(!Manager.addShortcut(Desc, &Error));   // 同 scope 同键位重复 → 拒绝(§6)
    UIShortcutDesc Bad{"Ctrl+O", EShortcutScope::Global, "cmd", "handler", "", false};
    CHECK(!Manager.addShortcut(Bad, &Error));    // command+handler 并存 → 拒绝

    int32_t InvokeCount = 0;
    Manager.OnInvoke = [&](UIShortcutDesc const&) {
        ++InvokeCount;
        return true;
    };
    UIKeyEvent Event;
    Event.Down = true;
    Event.Key = EKey::O;
    Event.Modifiers = EKeyModifier::Control;
    CHECK(Manager.dispatch(Event, nullptr));     // Workspace scope 不要求活跃窗口
    CHECK_EQ(InvokeCount, 1);
    // 长按重复: repeat=false 忽略.
    Event.Repeat = true;
    CHECK(!Manager.dispatch(Event, nullptr));
    CHECK_EQ(InvokeCount, 1);
}

// ============================ 清单与启动 =====================================

TEST_CASE(ManifestParsesAndStartsWindows)
{
    std::string const Path = writeTempFile("caelum_test_mwin.ui",
        windowJson("mwin", R"(, "activation_policy": "Always")"));
    std::string const ManifestPath = writeTempFile("caelum_test_manifest.json", std::string(R"({
      "kind": "manifest",
      "version": 1,
      "workspace": ".",
      "startup_windows": [ { "window": "caelum_test_mwin.ui", "params": {}, "activate": true } ],
      "windows": [ { "key": "mwin", "file": "caelum_test_mwin.ui", "singleton": true } ],
      "routes": [
        { "path": "/m/:id", "window": "caelum_test_mwin.ui", "mode": "Singleton",
          "relationship": "Top", "params": { "id": "{id}" }, "history": true }
      ],
      "shortcuts": [
        { "keys": "Ctrl+W", "scope": "Global", "command": "window.close", "window": "" }
      ],
      "buses": { "audio": [
        { "id": "master", "volume": 1.0 },
        { "id": "music", "parent": "master", "volume": 0.8 }
      ]}
    })"));
    UIApplication App;
    auto Loaded = App.loadManifest(ManifestPath);
    REQUIRE(Loaded.has_value());
    CHECK_EQ(App.media().busCount(), 2u);
    CHECK_EQ(App.shortcuts().count(), 1u);

    App.startup();
    App.frame();
    UIWindow* Window = App.windows().find("mwin");
    REQUIRE(Window != nullptr);
    CHECK(App.activeWindow() == Window);

    // 清单路由可用(按 key 打开).
    CHECK(App.router().navigate("/m/7"));
    CHECK_EQ(Window->params().at("id"), "7");
    removeTempFile(Path);
    removeTempFile(ManifestPath);
}

TEST_CASE(ManifestRejectsWrongKind)
{
    std::string const Path = writeTempFile("caelum_test_badmanifest.json",
                                           R"({ "kind": "window", "root": {} })");
    auto Parsed = parseManifestFile(Path);
    CHECK(!Parsed.has_value());
    removeTempFile(Path);
}

// ============================ 控件级 JSON 事件 ===============================

TEST_CASE(WidgetJsonHandlersFireThroughDispatcher)
{
    auto Adt = parseJson(R"({
      "root": { "type": "CanvasPanel", "id": "panel", "children": [
        { "type": "CanvasPanel", "id": "btn", "accept-events": true, "focusable": true,
          "events": { "on-click": "btn_click", "on-pressed": "btn_pressed",
                      "on-focus": "btn_focus", "on-blur": "btn_blur" },
          "slot": { "type": "CanvasSlot", "position": [10, 10], "size": [120, 40] } }
      ]}
    })");
    auto Loaded = UILoader::load(Adt);
    REQUIRE(Loaded.has_value());

    UIRoot Root;
    Root.setLogicalSize({800.0f, 600.0f});
    Root.attachChild(std::move(Loaded->Root));
    // 根下挂接的 Canvas 无锚点: 开启自动尺寸, 使其按内容展开(可命中).
    if (PanelSlot* Slot = Root.slot(0).asPanelSlot())
    {
        Slot->setAutoSize(true);
    }
    Root.frame();   // 消费失效并排布(命中测试依赖已排布的 bounds)

    int32_t Click = 0, Pressed = 0, Focus = 0, Blur = 0;
    UIHandlerRegistry& Handlers = UIHandlerRegistry::instance();
    Handlers.registerWidgetHandler("btn_click", [&](UIWidgetEvent const& Event) {
        if (Event.Target && Event.Target->id() == intern("btn")) ++Click;
        return true;
    });
    Handlers.registerWidgetHandler("btn_pressed", [&](UIWidgetEvent const&) {
        ++Pressed;
        return false;   // 未消费
    });
    Handlers.registerWidgetHandler("btn_focus", [&](UIWidgetEvent const&) {
        ++Focus;
        return false;
    });
    Handlers.registerWidgetHandler("btn_blur", [&](UIWidgetEvent const&) {
        ++Blur;
        return false;
    });

    UIPointerEvent Down;
    Down.Action = EPointerAction::Down;
    Down.X = 20.0f;
    Down.Y = 20.0f;
    Down.Clicks = 1;
    Root.processPointerEvent(Down);
    CHECK_EQ(Pressed, 1);
    CHECK_EQ(Focus, 1);   // 按下即聚焦(§2.2 Click 策略)

    UIPointerEvent Up = Down;
    Up.Action = EPointerAction::Up;
    Root.processPointerEvent(Up);
    CHECK_EQ(Click, 1);

    // 焦点转移到 nullptr → blur.
    Root.focus().clear();
    CHECK_EQ(Blur, 1);
}

// ============================ 跨窗口指针路由 =================================

TEST_CASE(PointerRoutesToTopmostWindow)
{
    std::string const TopPath = writeTempFile("caelum_test_ptr_top.ui",
        windowJson("ptr_top", R"(, "zorder": 2, "position": [0, 0], "size": [200, 200])"));
    std::string const BottomPath = writeTempFile("caelum_test_ptr_bot.ui",
        windowJson("ptr_bot", R"(, "zorder": 1, "position": [0, 0], "size": [200, 200])"));
    UIApplication App;
    auto Bottom = App.windows().open(BottomPath);
    auto Top = App.windows().open(TopPath);
    REQUIRE(Bottom.has_value());
    REQUIRE(Top.has_value());
    // 顶层窗口遮挡: 命中与激活都归它(§3.2).
    CHECK(App.hitTestWindow({50.0f, 50.0f}) == *Top);
    UIPointerEvent Down;
    Down.Action = EPointerAction::Down;
    Down.X = 50.0f;
    Down.Y = 50.0f;
    Down.Clicks = 1;
    App.processPointerEvent(Down);
    App.frame();
    CHECK(App.activeWindow() == *Top);
    removeTempFile(TopPath);
    removeTempFile(BottomPath);
}

TEST_CASE(MoveableWindowDragsFromEmptyArea)
{
    std::string const Path = writeTempFile("caelum_test_drag.ui",
        windowJson("drag_win", R"(, "moveable": true, "position": [100, 100],
                     "size": [300, 300], "zorder": 1)"));
    UIApplication App;
    auto Opened = App.windows().open(Path);
    REQUIRE(Opened.has_value());
    UIWindow* Window = *Opened;

    UIPointerEvent Down;
    Down.Action = EPointerAction::Down;
    Down.X = 150.0f;   // 窗口内空区(无子控件)
    Down.Y = 150.0f;
    Down.Clicks = 1;
    App.processPointerEvent(Down);

    UIPointerEvent Move;
    Move.Action = EPointerAction::Move;
    Move.X = 200.0f;
    Move.Y = 180.0f;
    App.processPointerEvent(Move);
    // 拖动: 新位置 = 指针 - 按下偏移(§3.2).
    CHECK(Window->position().x() == 150.0f);
    CHECK(Window->position().y() == 130.0f);

    UIPointerEvent Up = Move;
    Up.Action = EPointerAction::Up;
    App.processPointerEvent(Up);
    removeTempFile(Path);
}

// ============================ 绘制内核回归 ===================================
// 评审 P1-9: 恢复分段缓存/绘制路径的 frame()/paint/DrawList 级断言 ——
// 覆盖 P0-1(干净控件重发射双重变换)与局部重绘两证。

namespace {

// 计数面板: 记录 onPaint 调用次数(验证局部重绘跳过干净控件).
class CountingPanel final : public Panel
{
public:
    using Panel::Panel;
    void onPaint(PaintContext& Context) const override
    {
        ++PaintCount;
        Panel::onPaint(Context);
    }
    mutable int PaintCount{0};
};

// 画布槽位定位(根为 CanvasPanel, 子控件挂 CanvasSlot).
void placeCanvasChild(Widget& Child, float X, float Y, float W, float H)
{
    auto* Slot = static_cast<CanvasSlot*>(Child.slot());
    Slot->setPosition({X, Y});
    Slot->setSize({W, H});
}

// 批次裁剪矩形集合.
std::vector<Rect> batchClips(UIDrawList const& List)
{
    std::vector<Rect> Out;
    for (auto const& Batch : List.Batches)
    {
        if (Batch.Clip)
        {
            Out.push_back(*Batch.Clip);
        }
    }
    return Out;
}

bool hasVertexAt(UIDrawList const& List, Point P, float Eps = 0.5f)
{
    for (auto const& V : List.Vertices)
    {
        if (std::fabs(V.Position.x() - P.x()) <= Eps && std::fabs(V.Position.y() - P.y()) <= Eps)
        {
            return true;
        }
    }
    return false;
}

bool hasClipNear(std::vector<Rect> const& Clips, Rect R, float Eps = 0.5f)
{
    for (Rect const& C : Clips)
    {
        if (std::fabs(C.X - R.X) <= Eps && std::fabs(C.Y - R.Y) <= Eps &&
            std::fabs(C.W - R.W) <= Eps && std::fabs(C.H - R.H) <= Eps)
        {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE(P2PartialRepaintSkipsCleanSibling)
{
    UIRoot Root;
    Root.setLogicalSize({800, 600});

    auto A = std::make_unique<CountingPanel>();
    A->setBackgroundColor({1, 1, 1, 1});
    A->setCornerRadius(0);   // 直角: 断言顶点落于精确角落
    CountingPanel* APtr = A.get();
    REQUIRE(Root.attachChild(std::move(A)));
    placeCanvasChild(*APtr, 100, 50, 200, 40);

    auto B = std::make_unique<CountingPanel>();
    B->setBackgroundColor({1, 0, 0, 1});
    B->setCornerRadius(0);
    CountingPanel* BPtr = B.get();
    REQUIRE(Root.attachChild(std::move(B)));
    placeCanvasChild(*BPtr, 400, 50, 100, 40);

    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK_EQ(BPtr->PaintCount, 1);
    // 记录帧: A 顶点烘焙到根空间 (100,50)-(300,90), 裁剪 = (100,50,200,40).
    CHECK(hasVertexAt(Root.drawList(), {100, 50}));
    CHECK(hasVertexAt(Root.drawList(), {300, 90}));
    CHECK(hasClipNear(batchClips(Root.drawList()), {100, 50, 200, 40}));

    // 只弄脏 B: A 干净 → 分段缓存重发射(不重记录 onPaint).
    BPtr->setBackgroundColor({0, 1, 0, 1});
    CHECK(Root.frame());
    CHECK_EQ(BPtr->PaintCount, 2);
    CHECK_EQ(APtr->PaintCount, 1);
    // 评审 P0-1 症状: 旧实现此处 A 顶点双移 (200,100)-(400,140) 且裁剪
    // 塌缩为空矩形 (200,100,100,0) 整批消失 —— 修复后保持原位置且裁剪非空.
    CHECK(hasVertexAt(Root.drawList(), {100, 50}));
    CHECK(hasVertexAt(Root.drawList(), {300, 90}));
    CHECK(!hasVertexAt(Root.drawList(), {400, 140}));
    CHECK(hasClipNear(batchClips(Root.drawList()), {100, 50, 200, 40}));
    for (Rect const& C : batchClips(Root.drawList()))
    {
        CHECK(C.W > 0.0f);
        CHECK(C.H > 0.0f);
    }
}

TEST_CASE(P2PartialRepaintReemitsWithAncestorTransform)
{
    UIRoot Root;
    Root.setLogicalSize({800, 600});

    auto A = std::make_unique<CountingPanel>();
    A->setBackgroundColor({1, 1, 1, 1});
    A->setCornerRadius(0);   // 直角: 断言顶点落于精确角落
    CountingPanel* APtr = A.get();
    REQUIRE(Root.attachChild(std::move(A)));
    placeCanvasChild(*APtr, 100, 50, 200, 40);

    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK(hasVertexAt(Root.drawList(), {100, 50}));

    // 祖先(根)渲染变换平移 (50,25): 干净子控件按新祖先变换重发射, 恰好烘焙一次.
    RenderTransform RT;
    RT.Translation = {50, 25};
    Root.setRenderTransform(RT);
    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);   // 未重记录
    CHECK(hasVertexAt(Root.drawList(), {150, 75}));
    CHECK(hasVertexAt(Root.drawList(), {350, 115}));
    // 旧实现双重变换的特征点(平移被烘两次)不得出现.
    CHECK(!hasVertexAt(Root.drawList(), {250, 125}));
    CHECK(hasClipNear(batchClips(Root.drawList()), {150, 75, 200, 40}));
}

TEST_CASE(P0SegmentCacheReplayPreservesWidgetSpaceAfterMove)
{
    UIRoot Root;
    Root.setLogicalSize({800, 600});

    auto A = std::make_unique<CountingPanel>();
    A->setBackgroundColor({1, 1, 1, 1});
    A->setCornerRadius(0);   // 直角: 断言顶点落于精确角落
    CountingPanel* APtr = A.get();
    REQUIRE(Root.attachChild(std::move(A)));
    placeCanvasChild(*APtr, 100, 50, 200, 40);

    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);

    // 控件自身移动: 槽位 IVisual 只到父级, arrange 直接改 bounds, 子控件
    // 不重记录 —— 分段缓存为局部空间, 重发射按新 wrapper 烘焙一次即到位
    // (旧实现双重变换: 顶点 (400,150)-(600,190), 与父裁剪相交只剩 100 宽可见).
    placeCanvasChild(*APtr, 300, 100, 200, 40);
    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK(hasVertexAt(Root.drawList(), {300, 100}));
    CHECK(hasVertexAt(Root.drawList(), {500, 140}));
    CHECK(!hasVertexAt(Root.drawList(), {400, 150}));
    CHECK(hasClipNear(batchClips(Root.drawList()), {300, 100, 200, 40}));

    // 根级重绘(自身透明度变化, 传播到根) → A 干净重发射, 位置不变.
    Root.setOpacity(0.999f);
    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK(hasVertexAt(Root.drawList(), {300, 100}));
    CHECK(hasVertexAt(Root.drawList(), {500, 140}));
    CHECK(!hasVertexAt(Root.drawList(), {400, 150}));
    CHECK(hasClipNear(batchClips(Root.drawList()), {300, 100, 200, 40}));
}

// 分段缓存必须保留 onPaint 内部的变换(文字对齐偏移/复选框标签缩进等):
// 干净控件重放缓存时若丢掉内部 pushTransform, 文字会被画到控件原点(表现为
// 首帧正常、之后标签消失/文字左移被裁, 悬停触发重绘时又会闪回)。
class OffsetPaintPanel final : public Panel
{
public:
    using Panel::Panel;
    void onPaint(PaintContext& Context) const override
    {
        ++PaintCount;
        // 模拟 Checkbox 标签/TextBlock 对齐: onPaint 内部推一个平移再绘制.
        Context.pushTransform(Transform{1, 0, 0, 1, 28.0f, 3.0f});
        Context.fillRect({0, 0, 40, 10}, {1, 1, 1, 1});
        Context.popTransform();
    }
    mutable int PaintCount{0};
};

TEST_CASE(P2SegmentCacheReplayPreservesInnerPaintTransform)
{
    UIRoot Root;
    Root.setLogicalSize({800, 600});

    auto A = std::make_unique<OffsetPaintPanel>();
    OffsetPaintPanel* APtr = A.get();
    REQUIRE(Root.attachChild(std::move(A)));
    placeCanvasChild(*APtr, 100, 50, 200, 40);

    // 第 1 帧(onPaint 重绘): 内部平移 (28,3) 生效 → 矩形 (128,53)-(168,63).
    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK(hasVertexAt(Root.drawList(), {128, 53}));
    CHECK(hasVertexAt(Root.drawList(), {168, 63}));
    CHECK(!hasVertexAt(Root.drawList(), {100, 50}));

    // 根级重绘(不触及 A) → A 干净重放: 内部平移必须仍在, 顶点不得回到原点.
    Root.setOpacity(0.999f);
    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK(hasVertexAt(Root.drawList(), {128, 53}));
    CHECK(hasVertexAt(Root.drawList(), {168, 63}));
    CHECK(!hasVertexAt(Root.drawList(), {100, 50}));

    // 祖先变换变化(根平移)后再重放: 内部平移只叠加一次, 不重复烘焙.
    RenderTransform RT;
    RT.Translation = {50, 25};
    Root.setRenderTransform(RT);
    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK(hasVertexAt(Root.drawList(), {178, 78}));
    CHECK(hasVertexAt(Root.drawList(), {218, 88}));
    CHECK(!hasVertexAt(Root.drawList(), {150, 75}));
}

TEST_CASE(P0ResizeInvalidatesPaintOnBoundsSizeChange)
{
    // 评审 2026-12-23 实机: 窗口 resize 后背景图不缩放/按钮被裁切 —— 根因
    // arrange 改 Bounds 不置 Paint, 干净控件重发射旧尺寸分段缓存. 本用例:
    // 根逻辑尺寸变化 → 锚点拉伸子控件尺寸变化 → 必须重录 onPaint 且几何
    // 落到新尺寸.
    UIRoot Root;
    Root.setLogicalSize({800, 600});
    auto A = std::make_unique<CountingPanel>();
    A->setBackgroundColor({1, 1, 1, 1});
    A->setCornerRadius(0);
    CountingPanel* APtr = A.get();
    REQUIRE(Root.attachChild(std::move(A)));
    // 锚点拉伸: 子控件占根 25% 区域(100,50 起, 200x150).
    auto* Slot = static_cast<CanvasSlot*>(APtr->slot());
    Slot->setAnchors({0.125f, 0.0833f}, {0.375f, 0.3333f});
    Slot->setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});

    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 1);
    CHECK(hasVertexAt(Root.drawList(), {100, 50}));
    CHECK(hasVertexAt(Root.drawList(), {300, 200}));

    // 根逻辑尺寸翻倍 → 子控件锚点拉伸到 400x300; 尺寸变化必须重录.
    Root.setLogicalSize({1600, 1200});
    CHECK(Root.frame());
    CHECK_EQ(APtr->PaintCount, 2);   // 尺寸变化 → 重录(旧实现保持 1 → 旧几何)
    CHECK(hasVertexAt(Root.drawList(), {200, 100}));
    CHECK(hasVertexAt(Root.drawList(), {600, 400}));
    CHECK(!hasVertexAt(Root.drawList(), {300, 200}));   // 旧尺寸顶点不得残留
}

// ============================ test_ui1.json 结构诊断 =========================

TEST_CASE(TestUi1LoadsAndArranges)
{
    static constexpr char const* Candidates[] = {
        "assets/ui/test_ui1.json", "../assets/ui/test_ui1.json",
        "../../assets/ui/test_ui1.json", "../../../assets/ui/test_ui1.json",
    };
    std::expected<UILoadResult, std::string> Loaded;
    for (char const* Path : Candidates)
    {
        Loaded = UILoader::loadFile(Path);
        if (Loaded)
        {
            std::printf("[test_ui1] loaded from %s\n", Path);
            break;
        }
    }
    if (!Loaded)
    {
        std::printf("[test_ui1] 加载失败(首个候选错误): %s\n", Loaded.error().c_str());
        return;
    }
    for (std::string const& W : Loaded->Warnings)
    {
        std::printf("[test_ui1] warn: %s\n", W.c_str());
    }
    for (std::string const& E : Loaded->Errors)
    {
        std::printf("[test_ui1] error: %s\n", E.c_str());
    }
    UIRoot Root;
    Root.setLogicalSize({1920, 1080});
    // 与 Game::loadUI 相同: 根画布 StretchAll 铺满(0,0 → 1,1, 无偏移).
    CanvasSlot& RootSlot = Root.addChildToCanvas(std::move(Loaded->Root));
    RootSlot.setAnchors({0.0f, 0.0f}, {1.0f, 1.0f});
    RootSlot.setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});
    Root.frame();

    std::function<void(Widget const*, int)> Dump = [&](Widget const* W, int Depth) {
        std::string const Indent(static_cast<size_t>(Depth) * 2, ' ');
        Rect const B = W->bounds();
        std::printf("[test_ui1] %s%s vis=%d bounds=(%.1f,%.1f %.1fx%.1f) children=%zu\n",
                    Indent.c_str(), W->id().isValid() ? std::string(resolve(W->id())).c_str() : "?",
                    static_cast<int>(W->visibility()), B.X, B.Y, B.W, B.H, W->getChildCount());
        for (size_t I = 0; I < W->getChildCount(); ++I)
        {
            Dump(W->getChildAt(I), Depth + 1);
        }
    };
    if (Widget* Tree = Root.getChildAt(0))
    {
        Dump(Tree, 0);
    }
    std::printf("[test_ui1] drawlist: %zu verts / %zu batches\n",
                Root.drawList().Vertices.size(), Root.drawList().Batches.size());

    // 真实窗口 1280x720(InfraDriver 主窗口尺寸)下的排布.
    Root.setLogicalSize({1280, 720});
    Root.frame();
    if (Widget* Tree = Root.getChildAt(0))
    {
        std::printf("[test_ui1] --- 1280x720 ---\n");
        Dump(Tree, 0);
    }
    std::printf("[test_ui1] drawlist@720: %zu verts / %zu batches\n",
                Root.drawList().Vertices.size(), Root.drawList().Batches.size());
}
