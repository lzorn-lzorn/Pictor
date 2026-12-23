//
// UIModule.cpp — UI 子模块实现(caelum UIRoot 的注册 / 每帧驱动)
//

#include <engine/module/UIModule.hpp>

#include <engine/module/UISubsystem.hpp>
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
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/widgets/ImageAsset.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/platform/IWindowManager.hpp>

#include <algorithm>
#include <memory>

DECLARE_LOG_CATEGORY(LogUI, "#81C784");

namespace pictor {

// 渲染侧实现: caelum→mirfak 后端(图集纹理与绘制列表的接收者).
struct UISubsystem::Impl {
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
            LOG_WARNING(LogUI, "字体加载失败({}): {}", Path, E.what());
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

UISubsystem::~UISubsystem() = default;

mirfak::ui::UIDrawList& UISubsystem::retainedDrawList() noexcept {
    return Pimpl->Backend->mirfakList();
}

void UISubsystem::bindMainWindow(infra::WindowRef Window, infra::IWindowManager& Manager) {
    MainWindow = Window;
    WindowManager = &Manager;
}

void UISubsystem::applyWindowSchema(caelum::ui::UIWindowSchema const& Schema) {
    if (!WindowManager || MainWindow == infra::InvalidWindow) {
        return;
    }
    auto& WM = *WindowManager;
    // 标题(可被代码运行时覆盖).
    if (!Schema.Title.empty()) {
        WM.setTitle(MainWindow, Schema.Title);
    }
    // 位置: 显式非零时应用([0,0] = 引擎居中, 保持现状).
    if (Schema.Position.x() != 0 || Schema.Position.y() != 0) {
        infra::WindowState const State = WM.getState(MainWindow);
        WM.setBounds(MainWindow, infra::Rectangle{
            static_cast<int32_t>(Schema.Position.x()), static_cast<int32_t>(Schema.Position.y()),
            State.Bounds.Width, State.Bounds.Height});
    }
    // 尺寸: 字段缺省时由引擎决定(保持现状); 显式给出则应用(位置保持).
    infra::WindowState const State = WM.getState(MainWindow);
    if (Schema.Size.x() > 0 && Schema.Size.y() > 0 &&
        (Schema.Size.x() != State.Bounds.Width || Schema.Size.y() != State.Bounds.Height)) {
        WM.setBounds(MainWindow, infra::Rectangle{
            State.Bounds.X, State.Bounds.Y,
            static_cast<int32_t>(Schema.Size.x()), static_cast<int32_t>(Schema.Size.y())});
    }
    // 最小/最大尺寸.
    WM.setMinimumSize(MainWindow, static_cast<uint32_t>(Schema.MinSize.x()),
                      static_cast<uint32_t>(Schema.MinSize.y()));
    WM.setMaximumSize(MainWindow, static_cast<uint32_t>(Schema.MaxSize.x()),
                      static_cast<uint32_t>(Schema.MaxSize.y()));
    // 窗口基础能力(GenericWindow 属性; 策略前端执行, 视觉后端尽力实现).
    WM.setResizable(MainWindow, Schema.Resizable);
    WM.setMinimizable(MainWindow, Schema.Minimizable);
    WM.setMaximizable(MainWindow, Schema.Maximizable);
    WM.setClosable(MainWindow, Schema.Closable);
    WM.setDecorated(MainWindow, Schema.Decorated);
    WM.setFocusable(MainWindow, Schema.Focusable);
    WM.setModal(MainWindow, Schema.Modal);
    WM.setMoveable(MainWindow, Schema.Moveable);
    WM.setActive(MainWindow, Schema.Active);
    // 透明窗口仅创建期可设: 主窗口已创建, 后端拒绝时降级(记录日志).
    if (Schema.Transparent && !WM.setTransparent(MainWindow, true)) {
        LOG_WARNING(LogUI, "窗口 schema: transparent 仅创建期生效, 已创建窗口无法切换(忽略)");
    }
    // 外观(数据型): opacity / 宽高比 / 图标 / 命中测试区域.
    if (Schema.Opacity != 1.0f) {
        WM.setOpacity(MainWindow, Schema.Opacity);
    }
    if (Schema.AspectRatio.x() > 0 || Schema.AspectRatio.y() > 0) {
        WM.setAspectRatio(MainWindow, Schema.AspectRatio.x(), Schema.AspectRatio.y());
    }
    if (!Schema.Icon.empty()) {
        if (std::shared_ptr<caelum::ui::Image> IconImage =
                caelum::ui::loadImageAsset(Schema.Icon))
        {
            std::span<uint8_t const> const Pixels = IconImage->pixels();
            WM.setWindowIcon(MainWindow, IconImage->width(), IconImage->height(), Pixels);
        }
        else
        {
            LOG_WARNING(LogUI, "窗口 schema: icon \"{}\" 加载失败(忽略)", Schema.Icon);
        }
    }
    if (Schema.HitTestAreaSpecified) {
        if (Schema.HitTestDisabled) {
            WM.setHitTestable(MainWindow, false);   // "hittest-area": false → 全窗口不命中
        } else {
            WM.setHitTestable(MainWindow, true);
            WM.setHitTestArea(MainWindow, Schema.HitTestArea);
        }
    }
    // 层级与 Z 序(schema 机制 → GenericWindow 承载).
    WM.setAlwaysOnTop(MainWindow, Schema.AlwaysOnTop);
    if (Schema.AlwaysOnTop) {
        WM.setLayer(MainWindow, infra::EWindowLayer::Top);
    } else if (Schema.Modal) {
        WM.setLayer(MainWindow, infra::EWindowLayer::Modal);
    }
    WM.setZOrder(MainWindow, Schema.Zorder);
    // 全屏.
    if (Schema.Fullscreen) {
        WM.setFullscreen(MainWindow, infra::EFullscreenMode::Borderless, infra::InvalidMonitor);
    }
    // 可见性.
    if (!Schema.Visible) {
        WM.hideWindow(MainWindow);
    }
    // 子窗口布局属性挂到 GenericWindow(创建 Child/Owned 时由窗口管理器消费).
    if (infra::IGenericWindow* Win = WM.findWindow(MainWindow)) {
        Win->setChildDefaultPosition(static_cast<int32_t>(Schema.ChildDefaultPosition.x()),
                                     static_cast<int32_t>(Schema.ChildDefaultPosition.y()));
        Win->setOwnedDefaultPosition(static_cast<int32_t>(Schema.OwnedDefaultPosition.x()),
                                     static_cast<int32_t>(Schema.OwnedDefaultPosition.y()));
        Win->setChildrenLayout(Schema.ChildrenLayout);
    }
    LOG_INFO(LogUI, "窗口 schema 已应用到平台窗口(title=\"{}\", {}x{}, zorder={})",
             Schema.Title, Schema.Size.x(), Schema.Size.y(), Schema.Zorder);
}

namespace {

// SDL3 扫描码 → caelum EKey(物理键位; 数值为 SDL_SCANCODE_* 稳定定义).
caelum::ui::EKey keyFromScanCode(uint32_t ScanCode) noexcept {
    using caelum::ui::EKey;
    if (ScanCode >= 4 && ScanCode <= 29) {   // A..Z
        return static_cast<EKey>(static_cast<uint32_t>(EKey::A) + (ScanCode - 4));
    }
    if (ScanCode >= 30 && ScanCode <= 38) {  // 1..9
        return static_cast<EKey>(static_cast<uint32_t>(EKey::D1) + (ScanCode - 30));
    }
    switch (ScanCode) {
        case 39: return EKey::D0;        // SDL_SCANCODE_0
        case 40: return EKey::Return;    // SDL_SCANCODE_RETURN
        case 41: return EKey::Escape;    // SDL_SCANCODE_ESCAPE
        case 42: return EKey::Backspace; // SDL_SCANCODE_BACKSPACE
        case 43: return EKey::Tab;       // SDL_SCANCODE_TAB
        case 44: return EKey::Space;     // SDL_SCANCODE_SPACE
        case 73: return EKey::Insert;    // SDL_SCANCODE_INSERT
        case 74: return EKey::Home;      // SDL_SCANCODE_HOME
        case 75: return EKey::PageUp;    // SDL_SCANCODE_PAGEUP
        case 76: return EKey::Delete;    // SDL_SCANCODE_DELETE
        case 77: return EKey::End;       // SDL_SCANCODE_END
        case 78: return EKey::PageDown;  // SDL_SCANCODE_PAGEDOWN
        case 79: return EKey::Right;     // SDL_SCANCODE_RIGHT
        case 80: return EKey::Left;      // SDL_SCANCODE_LEFT
        case 81: return EKey::Down;      // SDL_SCANCODE_DOWN
        case 82: return EKey::Up;        // SDL_SCANCODE_UP
        default: break;
    }
    if (ScanCode >= 58 && ScanCode <= 69) {   // F1..F12
        return static_cast<EKey>(static_cast<uint32_t>(EKey::F1) + (ScanCode - 58));
    }
    return EKey::None;
}

// SDL_Keymod 位 → caelum EKeyModifier.
caelum::ui::EKeyModifier modifiersFromPlatform(uint16_t Mods) noexcept {
    using caelum::ui::EKeyModifier;
    EKeyModifier Out = EKeyModifier::None;
    if (Mods & 0x0003) Out = Out | EKeyModifier::Shift;     // LSHIFT|RSHIFT
    if (Mods & 0x00C0) Out = Out | EKeyModifier::Control;   // LCTRL|RCTRL
    if (Mods & 0x0300) Out = Out | EKeyModifier::Alt;       // LALT|RALT
    if (Mods & 0x0C00) Out = Out | EKeyModifier::Super;     // LGUI|RGUI
    return Out;
}

} // namespace

void UISubsystem::routePlatformEvent(infra::PlatformEvent const& Event) {
    if (!Root) {
        return;
    }
    switch (Event.Type) {
        case infra::EEventType::KeyDown:
        case infra::EEventType::KeyUp: {
            auto const& Key = Event.key();
            caelum::ui::UIKeyEvent Out;
            Out.Down      = Event.Type == infra::EEventType::KeyDown;
            Out.Key       = keyFromScanCode(Key.ScanCode);
            Out.Modifiers = modifiersFromPlatform(Key.Modifiers);
            Out.Repeat    = Key.Repeat;
            Out.Sequence  = Event.Seq;
            if (Out.Key != caelum::ui::EKey::None) {
                Root->ProcessKeyEvent(Out);
            }
            break;
        }
        case infra::EEventType::TextInput:
        case infra::EEventType::TextEditing: {
            auto const& Text = Event.text();
            caelum::ui::UITextEvent Out;
            Out.Editing     = Event.Type == infra::EEventType::TextEditing;
            Out.Text        = Text.Text;
            Out.CursorStart = Text.CursorStart;
            Out.CursorLength = Text.CursorLength;
            Root->ProcessTextEvent(Out);
            break;
        }
        case infra::EEventType::DropFile: {
            if (!OnDropFiles.isEmpty()) {
                OnDropFiles(Event.drop().Files);
            }
            break;
        }
        case infra::EEventType::DropText: {
            if (!OnDropFiles.isEmpty()) {
                std::vector<std::string> Files{Event.drop().Text};
                OnDropFiles(Files);
            }
            break;
        }
        case infra::EEventType::WindowFocusGained:
            Root->notifyWindowFocus(true);
            break;
        case infra::EEventType::WindowFocusLost:
            Root->notifyWindowFocus(false);
            break;
        default:
            break;
    }
}

void UISubsystem::declare(DependencyBuilder& Deps) {
    Deps.inStage(EStage::Presentation);
    // 逻辑尺寸来自交换链(RHI 由 renderer 子系统启动)
    Deps.require("renderer", EReadiness::FullyReady);
}

std::expected<void, infra::TaskError> UISubsystem::onInitialize(infra::JobContext&) {
    Root = std::make_unique<caelum::ui::UIRoot>();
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

void UISubsystem::onShutdown() noexcept {
    // 先关文本服务(图集纹理经渲染后端销毁), 再释放后端与 UI 根.
    caelum::ui::FontService::self().shutdown();
    Root.reset();
    Pimpl.reset();
}

void UISubsystem::onDeviceRecovered() noexcept {
    try {
        // 评审 P1-1 遗留接线: tryRecoverDevice 重建后 UIRenderer 槽位表全新,
        // 而旧 handle→slot 映射若留存会导致 ①旧纹理(图集/图片)渲染为白图
        // ②新纹理复用槽位 id 与旧句柄错位. 顺序:
        //   ① 后端重绑新 UIRenderer + 清空旧句柄映射(此后旧句柄的销毁经
        //      空映射 no-op, 不会误删新渲染器的同名槽位);
        //   ② 字形图集缓存作废(页纹理句柄作废; 字体句柄保留) → 下次排版
        //      重新光栅化并上传;
        //   ③ 全树纹理失效: ImageWidget 销毁旧句柄(no-op)并下一帧重建上传,
        //      TextWidget 强制重新排版(旧 TextLayout 引用的图集句柄已作废).
        Pimpl->Backend->rebind(mirfak::RenderService::self().backend().ui());
        caelum::ui::FontService::self().invalidateAtlases();
        Root->invalidateTextures();
        LOG_INFO(LogUI, "设备重建完成: 纹理通道已重注册(图集作废 + 全树失效重传)");
    } catch (std::exception const& E) {
        LOG_ERROR(LogUI, "设备重建后的纹理重注册失败(下帧可重试): {}", E.what());
    } catch (...) {
        LOG_ERROR(LogUI, "设备重建后的纹理重注册未知异常(下帧可重试)");
    }
}

void UIModule::declareDependencies(ModuleDependencyBuilder& Deps) {
    // 帧输入与逻辑尺寸来自渲染模块(模块级硬依赖, 加载顺序亦依赖)
    Deps.requireModule("renderer");
}

void UIModule::registerSubsystems(ISubsystemRegistry& Registry) {
    auto Sub = std::make_unique<UISubsystem>();
    Ui = Sub.get();                      // 保留访问指针; 所有权随注册转移
    Registry.add(std::move(Sub));
}

std::expected<void, infra::TaskError> UIModule::onPostInitialize(ISubsystemRegistry& Registry) {
    // 跨模块接线: 帧输入来自渲染子系统的每帧快照
    RendererSub = static_cast<RendererSubsystem*>(Registry.find("renderer"));
    if (!RendererSub) {
        return std::unexpected(infra::makeScopeFailedError("ui 依赖的 renderer 子系统缺失"));
    }
    // 上层绑定平台主窗口(GenericWindow; 底座窗口管理器为底层所有者).
    Ui->bindMainWindow(RendererSub->mainWindow(), RendererSub->windowManager());
    return {};
}

std::expected<void, infra::TaskError> UIModule::tick(float DeltaSeconds) {
    try {
        // 评审 P1-4: 设备丢失/重建期间跳过 UI 帧 —— tryRecoverDevice(渲染
        // 模块)会释放旧渲染服务, 此时经后端绘制即解引用已释放的 UIRenderer;
        // 恢复边沿(本帧/上帧重建完成)先做纹理重注册再继续本帧.
        bool const Lost = RendererSub->isDeviceLost();
        if (Lost) {
            WasDeviceLost = true;
            return {};
        }
        if (WasDeviceLost) {
            WasDeviceLost = false;
            Ui->onDeviceRecovered();
        }

        caelum::ui::UIRoot& Root = Ui->root();

        // ① 逻辑尺寸 = 窗口逻辑点尺寸(高 DPI 下 != 交换链像素; 渲染层按
        //    DpiScale 做逻辑→像素换算, §3.5). 输入坐标同为逻辑点, 两者一致.
        render::WindowMetrics const Metrics = RendererSub->windowMetrics();
        Root.setLogicalSize({ Metrics.LogicalWidth, Metrics.LogicalHeight });
        Root.setDpiScale(Metrics.DpiScale);

        // ② 帧输入翻译(Renderer 快照 → UIPointerEvent; 主键归一化为 0)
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

        // ②.5 平台事件 → UI 层(键盘/文本/拖放/焦点; A 方案上层路由).
        for (infra::PlatformEvent const& Event : RendererSub->frameEvents()) {
            Ui->routePlatformEvent(Event);
        }

        // ③ 计时推进 → 失效消费 + 绘制列表重建 → 清空延迟销毁队列
        Root.tick(DeltaSeconds);
        Root.frame();
        Root.flushPendingDestroy();
    } catch (std::exception const& E) {
        LOG_ERROR(LogUI, "UI tick 异常(单帧丢弃, 继续运行): {}", E.what());
    } catch (...) {
        LOG_ERROR(LogUI, "UI tick 未知异常(单帧丢弃, 继续运行)");
    }

    // 临时诊断: 每 60 帧打印一次(排障用; 之后恢复首帧).
    if (++UIModuleFrameIndex <= 3) {
        mirfak::ui::UIDrawList const& List = Ui->retainedDrawList();
        LOG_INFO(LogUI, "UI 帧统计: 顶点 {}, 命令 {}; 逻辑 {:.0f}x{:.0f} dpi {:.1f} 交换链 {}x{}",
                 List.Vertices.size(), List.Commands.size(),
                 Ui->root().bounds().W, Ui->root().bounds().H, Ui->root().dpiScale(),
                 rhi::RhiSystem::self().swapchainWidth(), rhi::RhiSystem::self().swapchainHeight());
    }
    return {};
}

} // namespace pictor
