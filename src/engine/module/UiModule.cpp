//
// UiModule.cpp — UI 子模块实现(caelum UiRoot 的注册 / 每帧驱动)
//

#include <engine/module/UiModule.hpp>

#include <engine/module/UiSubsystem.hpp>
#include <engine/renderer/RendererSubsystem.hpp>
#include <engine/ui/CaelumMirfakBackend.hpp>

#include <infra/platform/font/IFontProvider.hpp>
#include <infra/platform/font/SystemFontDiscovery.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/RenderService.hpp>

#include <caelum/Events.hpp>
#include <caelum/FontService.hpp>
#include <caelum/Root.hpp>

#include <infra/logger/Logger.hpp>

#include <algorithm>
#include <memory>

DECLARE_LOG_CATEGORY(LogUi, "#81C784");

namespace pictor {

// 渲染侧实现: caelum→mirfak 后端(图集纹理与绘制列表的接收者).
struct UiSubsystem::Impl {
    std::unique_ptr<CaelumMirfakBackend> Backend;
};

namespace {

/**
 * @brief 为 caelum 文本服务配置默认字体: 系统字体发现经 infra 平台层
 *        (IFontProvider + SystemFontDiscovery: 枚举带路径字体 + FreeType
 *        覆盖度打分, __ui SystemFonts 的收编), 失败/无能力时回退常见
 *        路径直试.
 *
 * 主字体 = 拉丁+CJK 全覆盖的系统字体(如 PingFang SC, 单一字体渲染双语);
 * 回退链 = 其余高分文本字体 + emoji 字体(缺字形/彩色 emoji 时逐簇替换).
 */
void setupDefaultFonts(caelum::ui::FontService& Fonts)
{
    auto Provider = infra::platform::createNativeFontProvider();
    std::vector<caelum::ui::FontHandle> Fallbacks;
    auto const LoadOrSkip = [&Fonts](std::string const& Path) {
        caelum::ui::FontHandle Handle;
        try
        {
            Handle = Fonts.loadFont(Path);
        }
        catch (std::exception const& E)
        {
            LOG_WARNING(LogUi, "字体加载失败({}): {}", Path, E.what());
        }
        return Handle;
    };

    if (Provider)
    {
        // ① 系统字体路径发现(infra/platform/font; 级联表无路径不可用,
        //    必须走枚举 + 覆盖度打分).
        infra::platform::SystemFontSet const Discovered =
            infra::platform::discoverSystemFontPaths(*Provider);

        // ② 主字体: 发现首项(拉丁+CJK 全覆盖); 发现为空则显式匹配 Helvetica.
        for (std::string const& Path : Discovered.TextFontPaths)
        {
            caelum::ui::FontHandle const Handle = LoadOrSkip(Path);
            if (Handle.Value)
            {
                Fonts.setDefaultFont(Handle);
                break;
            }
        }
        if (Fonts.defaultFont().Value == 0)
        {
            infra::FontMatchRequest Request;
            Request.FamilyName = "Helvetica";
            Request.Weight = 400;
            if (infra::FontMatchResult const Match = Provider->matchFont(Request);
                !Match.Font.SourcePath.empty())
            {
                Fonts.setDefaultFont(LoadOrSkip(Match.Font.SourcePath));
            }
        }

        // ③ 回退链: 其余文本字体 + emoji(去重, 不含主字体自身).
        for (std::string const& Path : Discovered.TextFontPaths)
        {
            if (Fallbacks.size() >= 8)
            {
                break;
            }
            caelum::ui::FontHandle const Handle = LoadOrSkip(Path);
            if (Handle.Value && Handle.Value != Fonts.defaultFont().Value &&
                std::find(Fallbacks.begin(), Fallbacks.end(), Handle) == Fallbacks.end())
            {
                Fallbacks.push_back(Handle);
            }
        }
        for (std::string const& Path : Discovered.EmojiFontPaths)
        {
            if (Fallbacks.size() >= 8)
            {
                break;
            }
            caelum::ui::FontHandle const Handle = LoadOrSkip(Path);
            if (Handle.Value && Handle.Value != Fonts.defaultFont().Value &&
                std::find(Fallbacks.begin(), Fallbacks.end(), Handle) == Fallbacks.end())
            {
                Fallbacks.push_back(Handle);
            }
        }
        Fonts.setDefaultFallbackFonts(std::move(Fallbacks));
    }

    // ④ 本机兜底(系统发现不可用/其余平台): 常见路径直试; 全部失败则默认
    //    字体为空, 文本控件降级为近似度量(headless 不崩溃).
    if (Fonts.defaultFont().Value == 0)
    {
#if defined(_WIN32)
        for (char const* Path : { "C:/Windows/Fonts/msyh.ttc",
                                  "C:/Windows/Fonts/simhei.ttf",
                                  "C:/Windows/Fonts/simsun.ttc",
                                  "C:/Windows/Fonts/segoeui.ttf" })
#else
        for (char const* Path : { "/System/Library/Fonts/STHeiti Light.ttc",
                                  "/System/Library/Fonts/Hiragino Sans GB.ttc",
                                  "/System/Library/Fonts/PingFang.ttc",
                                  "/System/Library/Fonts/Helvetica.ttc" })
#endif
        {
            caelum::ui::FontHandle const Handle = LoadOrSkip(Path);
            if (Handle.Value)
            {
                Fonts.setDefaultFont(Handle);
                break;
            }
        }
    }
}

} // namespace

UiSubsystem::~UiSubsystem() = default;

mirfak::ui::UIDrawList& UiSubsystem::retainedDrawList() noexcept {
    return Pimpl->Backend->mirfakList();
}

void UiSubsystem::declare(DependencyBuilder& Deps) {
    Deps.inStage(EStage::Presentation);
    // 逻辑尺寸来自交换链(RHI 由 renderer 子系统启动)
    Deps.require("renderer", EReadiness::FullyReady);
}

std::expected<void, infra::TaskError> UiSubsystem::onInitialize(infra::JobContext&) {
    Root = std::make_unique<caelum::ui::UiRoot>();
    Pimpl = std::make_unique<Impl>();

    // ① caelum → mirfak 渲染后端(纹理槽位落在 mirfak UIRenderer).
    Pimpl->Backend = std::make_unique<CaelumMirfakBackend>(
        mirfak::RenderService::self().backend().ui());
    Root->setRenderer(Pimpl->Backend.get());

    // ② 文字子系统: caelum FontService(低层 FreeType/HarfBuzz 经
    //    infra PlatformFont; 字形图集经 ① 的渲染后端上传) + 系统字体发现
    //    (infra 平台层 IFontProvider → matchFont/fallbackChain).
    caelum::ui::FontService::self().initialize(*Pimpl->Backend);
    setupDefaultFonts(caelum::ui::FontService::self());
    return {};
}

void UiSubsystem::onShutdown() noexcept {
    // 先关文本服务(图集纹理经渲染后端销毁), 再释放后端与 UI 根.
    caelum::ui::FontService::self().shutdown();
    Root.reset();
    Pimpl.reset();
}

void UiModule::declareDependencies(ModuleDependencyBuilder& Deps) {
    // 帧输入与逻辑尺寸来自渲染模块(模块级硬依赖, 加载顺序亦依赖)
    Deps.requireModule("renderer");
}

void UiModule::registerSubsystems(ISubsystemRegistry& Registry) {
    auto Sub = std::make_unique<UiSubsystem>();
    Ui = Sub.get();                      // 保留访问指针; 所有权随注册转移
    Registry.add(std::move(Sub));
}

std::expected<void, infra::TaskError> UiModule::onPostInitialize(ISubsystemRegistry& Registry) {
    // 跨模块接线: 帧输入来自渲染子系统的每帧快照
    RendererSub = static_cast<RendererSubsystem*>(Registry.find("renderer"));
    if (!RendererSub) {
        return std::unexpected(infra::makeScopeFailedError("ui 依赖的 renderer 子系统缺失"));
    }
    return {};
}

std::expected<void, infra::TaskError> UiModule::tick(float DeltaSeconds) {
    try {
        caelum::ui::UiRoot& Root = Ui->root();

        // ① 逻辑尺寸 = 窗口逻辑点尺寸(高 DPI 下 != 交换链像素; 渲染层按
        //    DpiScale 做逻辑→像素换算, §3.5). 输入坐标同为逻辑点, 两者一致.
        render::WindowMetrics const Metrics = RendererSub->windowMetrics();
        Root.setLogicalSize({ Metrics.LogicalWidth, Metrics.LogicalHeight });
        Root.setDpiScale(Metrics.DpiScale);

        // ② 帧输入翻译(Renderer 快照 → UiPointerEvent; 主键归一化为 0)
        render::MouseState const& Mouse = RendererSub->frameMouse();
        if (Mouse.Pressed) {
            Root.processPointerEvent({ .Action = caelum::ui::EPointerAction::Down,
                                       .X = Mouse.X, .Y = Mouse.Y,
                                       .Sequence = ++EventSequence });
        }
        if (Mouse.Released) {
            Root.processPointerEvent({ .Action = caelum::ui::EPointerAction::Up,
                                       .X = Mouse.X, .Y = Mouse.Y,
                                       .Sequence = ++EventSequence });
        }
        Root.processPointerEvent({ .Action = caelum::ui::EPointerAction::Move,
                                   .X = Mouse.X, .Y = Mouse.Y,
                                   .Sequence = ++EventSequence });

        // ③ 计时推进 → 失效消费 + 绘制列表重建 → 清空延迟销毁队列
        Root.tick(DeltaSeconds);
        Root.frame();
        Root.flushPendingDestroy();
    } catch (std::exception const& E) {
        LOG_ERROR(LogUi, "UI tick 异常(单帧丢弃, 继续运行): {}", E.what());
    } catch (...) {
        LOG_ERROR(LogUi, "UI tick 未知异常(单帧丢弃, 继续运行)");
    }

    // 临时诊断: 每 60 帧打印一次(排障用; 之后恢复首帧).
    if (++UiModuleFrameIndex <= 3) {
        mirfak::ui::UIDrawList const& List = Ui->retainedDrawList();
        LOG_INFO(LogUi, "UI 帧统计: 顶点 {}, 命令 {}; 逻辑 {:.0f}x{:.0f} dpi {:.1f} 交换链 {}x{}",
                 List.Vertices.size(), List.Commands.size(),
                 Ui->root().bounds().W, Ui->root().bounds().H, Ui->root().dpiScale(),
                 rhi::RhiSystem::self().swapchainWidth(), rhi::RhiSystem::self().swapchainHeight());
    }
    return {};
}

} // namespace pictor
