// UIWindowManager.cpp — 多窗口管理实现(补充方案 §1).
//
// 关键语义:
//   * 关闭级联(§1.5): 先递归关闭 child_windows(其 on_close 可连带中止
//     父关闭)→ 父 on_close → 返回 true 后强制销毁 owned_windows;
//   * 被持有窗口 zorder 强制 = 持有者 + 1(§1.4);
//   * 独占窗口(§1.4): 显示时最小化其余 Normal 层窗口, 关闭时恢复;
//   * 延迟销毁: 事件回调栈内不析构窗口, 帧末 flushDestroyed 统一释放.

#include <caelum/UIWindowManager.hpp>

#include <caelum/UIWindowLoader.hpp>

#include <algorithm>

namespace caelum::ui{
namespace{
// 路径统一分隔符(workspace 前缀剥离用).
std::string normalizedPath(std::string_view Path) {
    std::string Out(Path);
    for (char &Ch: Out) {
        if (Ch == '\\') {
            Ch = '/';
        }
    }
    return Out;
}

// 窗口 key 决议(§1.3): schema.key > 文件相对 workspace 路径 > 原路径.
std::string resolveKey(UIWindowSchema const &Schema,
                       std::string_view      Path,
                       std::string_view      Workspace) {
    if (!Schema.Key.empty()) {
        return Schema.Key;
    }
    std::string FilePath = normalizedPath(Path);
    if (!Workspace.empty() && Workspace != ".") {
        std::string Root = normalizedPath(Workspace);
        if (FilePath.starts_with(Root + "/")) {
            return FilePath.substr(Root.size() + 1);
        }
    }
    return FilePath;
}

// 子窗口文件路径决议: schema.workspace > 父窗口文件目录.
std::string resolveChildPath(UIWindow const &Parent, std::string_view Declared) {
    std::string Workspace = Parent.schema().Workspace;
    if (Workspace.empty()) {
        // 父窗口文件所在目录.
        std::string  Source = normalizedPath(Parent.sourcePath());
        size_t const Slash  = Source.find_last_of('/');
        Workspace           = Slash == std::string::npos ? "." : Source.substr(0, Slash);
    }
    if (Workspace.empty() || Workspace == ".") {
        return std::string(Declared);
    }
    return Workspace + "/" + std::string(Declared);
}
} // namespace

UIWindowManager::~UIWindowManager() {
    // 强制清空: 先销毁子级引用结构, 再按注册表释放.
    for (auto &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> &Window: Instances) {
            if (Window) {
                Window->ChildWindows.clear();
                Window->OwnedWindows.clear();
            }
        }
    }
    Windows.clear();
    PendingDestroy.clear();
}

std::expected<UIWindow *, std::string> UIWindowManager::load(std::string_view Path, std::string_view Workspace) {
    auto Loaded = UIWindowLoader::loadFile(Path);
    if (!Loaded) {
        return std::unexpected(Loaded.error());
    }
    std::string const Key = resolveKey(Loaded->Schema, Path, Workspace);
    if (Key.empty()) {
        return std::unexpected("窗口 key 决议为空(检查 schema.key 与文件路径)");
    }
    std::vector<std::unique_ptr<UIWindow> > &Instances = Windows[Key];
    auto const                               Instance  = static_cast<uint32_t>(Instances.size());
    auto                                     Window    = std::make_unique<UIWindow>(std::move(Loaded->Schema), Key, Instance);
    Window->SourcePath                                 = normalizedPath(Path);
    Window->CreateSequenceValue                        = ++CreateSequenceCounter;
    Window->attachRoot(std::move(Loaded->Root));
    restoreGeometryFor(*Window);
    Instances.push_back(std::move(Window));
    OnWindowCreated(*Instances.back());
    return Instances.back().get();
}

void UIWindowManager::declareWindow(std::string_view Key, std::string_view File) {
    KeyToFile.insert_or_assign(std::string(Key), std::string(File));
}

std::expected<UIWindow *, std::string> UIWindowManager::open(
    std::string_view     KeyOrPath,
    UIOpenOptions const &Options) {
    std::string const KeyInput(KeyOrPath);
    // 已加载实例查找: 先按注册表 key, 再按源文件路径(文件路径打开的窗口
    // 其 key 可能是 schema.key, 与路径不一致).
    UIWindow*         ExistingInstance = find(KeyInput);
    if (!ExistingInstance) {
        for (auto const &[Key, Instances]: Windows) {
            (void) Key;
            for (std::unique_ptr<UIWindow> const &Instance: Instances) {
                if (Instance && Instance->sourcePath() == KeyInput) {
                    ExistingInstance = Instance.get();
                    break;
                }
            }
            if (ExistingInstance) {
                break;
            }
        }
    }
    EOpenMode const Mode = Options.Mode.value_or(
                                                 ExistingInstance ? ExistingInstance->schema().OpenModeDefault : EOpenMode::New);

    // Singleton/Reuse: 复用已加载实例(§1.2).
    if (Mode != EOpenMode::New && ExistingInstance) {
        if (Mode == EOpenMode::Singleton) {
            ExistingInstance->setParams(Options.Params);
            ExistingInstance->setRoutePath(Options.RoutePath);
            ExistingInstance->setOpenerKey(Options.OpenerKey);
            if (ExistingInstance->state() == EWindowState::Hidden) {
                show(*ExistingInstance);
            }
            else if (ExistingInstance->state() == EWindowState::Minimized) {
                restore(*ExistingInstance);
            }
            return ExistingInstance;
        }
        // Reuse: 复用隐藏实例; 无隐藏实例则新建.
        std::vector<std::unique_ptr<UIWindow> > &Instances =
            Windows[std::string(ExistingInstance->key())];
        for (std::unique_ptr<UIWindow> &Instance: Instances) {
            if (Instance && Instance->state() == EWindowState::Hidden) {
                Instance->setParams(Options.Params);
                Instance->setRoutePath(Options.RoutePath);
                Instance->setOpenerKey(Options.OpenerKey);
                show(*Instance);
                return Instance.get();
            }
        }
    }

    // 新建实例: 按文件加载(清单注册 key → 文件; 否则把 KeyOrPath 当路径).
    std::string const FilePath = [&]() -> std::string {
        auto It = KeyToFile.find(KeyInput);
        return It != KeyToFile.end() ? It->second : KeyInput;
    }();
    auto Loaded = UIWindowLoader::loadFile(FilePath);
    if (!Loaded) {
        return std::unexpected(Loaded.error());
    }
    std::string const                        Key       = resolveKey(Loaded->Schema, FilePath, {});
    std::vector<std::unique_ptr<UIWindow> > &Instances = Windows[Key];
    uint32_t const                           Instance  = static_cast<uint32_t>(Instances.size());
    auto                                     Window    = std::make_unique<UIWindow>(std::move(Loaded->Schema), Key, Instance);
    Window->SourcePath                                 = normalizedPath(FilePath);
    Window->CreateSequenceValue                        = ++CreateSequenceCounter;
    Window->attachRoot(std::move(Loaded->Root));
    Window->setParams(Options.Params);
    Window->setRoutePath(Options.RoutePath);
    Window->setOpenerKey(Options.OpenerKey);
    restoreGeometryFor(*Window);

    // 父子/持有关系(§1.5): 位置与 zorder 规则.
    if (!Options.ParentKey.empty()) {
        UIWindow* Parent = find(Options.ParentKey);
        if (!Parent) {
            return std::unexpected("父窗口未找到: " + Options.ParentKey);
        }
        Window->ParentWindow = Parent;
        if (Options.Relationship == EWindowRelationship::Child) {
            Parent->ChildWindows.push_back(Window.get());
            Point const Offset = Parent->schema().ChildDefaultPosition;
            Window->setPosition({
                                    Parent->position().x() + Offset.x(),
                                    Parent->position().y() + Offset.y()
                                });
        }
        else if (Options.Relationship == EWindowRelationship::Owned) {
            Parent->OwnedWindows.push_back(Window.get());
            Point const Offset = Parent->schema().OwnedDefaultPosition;
            Window->setPosition({
                                    Parent->position().x() + Offset.x(),
                                    Parent->position().y() + Offset.y()
                                });
            Window->ZorderValue = Parent->zorder() + 1; // 强制持有者 + 1(§1.4)
        }
    }

    Instances.push_back(std::move(Window));
    UIWindow* Result = Instances.back().get();
    OnWindowCreated(*Result);

    emitEvent(*Result, EWindowEvent::Open);
    if (Result->schema().Visible) {
        show(*Result);
    }
    openDeclaredChildren(*Result); // open() 自身继续级联其声明的子窗口
    return Result;
}

void UIWindowManager::openDeclaredChildren(UIWindow &Window) {
    // 级联创建 schema 声明的子窗口/持有窗口(§1.5); CascadingFiles 防环:
    // 祖先链上已打开的同一文件不再重复打开, 兄弟声明互不影响.
    auto OpenOne = [&](std::string_view Declared, EWindowRelationship Relationship) {
        std::string const ChildPath = normalizedPath(resolveChildPath(Window, Declared));
        if (!CascadingFiles.insert(ChildPath).second) {
            return;
        }
        UIOpenOptions Options;
        Options.Relationship                          = Relationship;
        Options.ParentKey                             = std::string(Window.key());
        Options.OpenerKey                             = std::string(Window.key());
        std::expected<UIWindow *, std::string> Opened = open(ChildPath, Options);
        CascadingFiles.erase(ChildPath);
        if (!Opened) {
            // 子窗口打开失败: 告警经 open 返回错误, 这里记录后继续.
            (void) Opened.error();
        }
    };
    for (std::string const &Child: Window.schema().ChildWindows) {
        OpenOne(Child, EWindowRelationship::Child);
    }
    for (std::string const &Owned: Window.schema().OwnedWindows) {
        OpenOne(Owned, EWindowRelationship::Owned);
    }
}

bool UIWindowManager::close(UIWindow &Window, bool Force) {
    if (Window.StateValue == EWindowState::Closed || Window.StateValue == EWindowState::Destroyed) {
        return true;
    }
    if (Window.StateValue == EWindowState::Closing) {
        return false;
    }

    // ① 递归关闭 child_windows(其 on_close 可连带中止父关闭, §1.5).
    std::vector<UIWindow *> Children = Window.ChildWindows;
    for (UIWindow* Child: Children) {
        if (Child && !close(*Child, Force)) {
            return false;
        }
    }

    // ② 父窗口 on_close.
    EWindowState const PreviousState = Window.StateValue;
    if (!Force) {
        Window.StateValue = EWindowState::Closing;
        if (!emitEvent(Window, EWindowEvent::Close)) {
            Window.StateValue = PreviousState; // 处理器阻止关闭
            return false;
        }
    }

    // ③ 强制销毁 owned_windows(生命周期绑定, 跳过 on_close).
    std::vector<UIWindow *> Owned = Window.OwnedWindows;
    for (UIWindow* OwnedWindow: Owned) {
        if (OwnedWindow) {
            destroy(*OwnedWindow);
        }
    }

    // ④ 独占恢复 + 几何保存.
    restoreMinimizedFor(Window);
    saveGeometry(Window);

    // ⑤ 完成: on_destroy → 摘除关系 → 队列销毁.
    Window.StateValue = EWindowState::Closed;
    emitEvent(Window, EWindowEvent::Destroy);
    detachFromParent(Window);
    if (ActiveWindow == &Window) {
        ActiveWindow = nullptr;
    }
    queueDestroy(Window);
    return true;
}

void UIWindowManager::destroy(UIWindow &Window) {
    if (Window.StateValue == EWindowState::Destroyed) {
        return;
    }
    if (Window.StateValue == EWindowState::Closed) {
        queueDestroy(Window); // 已在销毁路径(可能重复入队, queueDestroy 幂等)
        return;
    }
    // 强制路径: 子窗口/持有窗口一并销毁, 无 on_close 确认.
    std::vector<UIWindow *> Children = Window.ChildWindows;
    for (UIWindow* Child: Children) {
        if (Child) {
            destroy(*Child);
        }
    }
    std::vector<UIWindow *> Owned = Window.OwnedWindows;
    for (UIWindow* OwnedWindow: Owned) {
        if (OwnedWindow) {
            destroy(*OwnedWindow);
        }
    }
    Window.StateValue = EWindowState::Closed;
    emitEvent(Window, EWindowEvent::Destroy);
    detachFromParent(Window);
    if (ActiveWindow == &Window) {
        ActiveWindow = nullptr;
    }
    queueDestroy(Window);
}

void UIWindowManager::show(UIWindow &Window) {
    if (Window.StateValue == EWindowState::Shown ||
        Window.StateValue == EWindowState::Maximized) {
        return;
    }
    if (Window.SchemaValue.Exclusive) {
        minimizeAllOthersFor(Window); // 独占: 最小化其余 Normal 层窗口(§1.4)
    }
    Window.StateValue = EWindowState::Shown;
    emitEvent(Window, EWindowEvent::Show);
}

void UIWindowManager::hide(UIWindow &Window) {
    if (Window.StateValue != EWindowState::Shown) {
        return;
    }
    Window.StateValue = EWindowState::Hidden;
    emitEvent(Window, EWindowEvent::Hide);
}

void UIWindowManager::minimize(UIWindow &Window) {
    if (!Window.SchemaValue.Minimizable || Window.StateValue == EWindowState::Minimized) {
        return;
    }
    Window.StateValue = EWindowState::Minimized;
    emitEvent(Window, EWindowEvent::Minimize);
}

void UIWindowManager::maximize(UIWindow &Window) {
    if (!Window.SchemaValue.Maximizable || Window.StateValue == EWindowState::Maximized) {
        return;
    }
    Window.StateValue = EWindowState::Maximized;
    emitEvent(Window, EWindowEvent::Maximize);
}

void UIWindowManager::restore(UIWindow &Window) {
    if (Window.StateValue != EWindowState::Minimized &&
        Window.StateValue != EWindowState::Maximized) {
        return;
    }
    Window.StateValue = EWindowState::Shown;
    emitEvent(Window, EWindowEvent::Restore);
}

void UIWindowManager::restack(UIWindow &Window, int32_t Zorder) {
    Window.ZorderValue = Zorder; // 运行时 zorder, 不写回 json(§1.4)
}

void UIWindowManager::moveWindow(UIWindow &Window, Point NewPosition) {
    Window.setPosition(NewPosition);
    emitEvent(Window, EWindowEvent::Move);
}

UIWindow *UIWindowManager::find(std::string_view Key, uint32_t Instance) const noexcept {
    auto It = Windows.find(std::string(Key));
    if (It == Windows.end() || Instance >= It->second.size()) {
        return nullptr;
    }
    return It->second[Instance].get();
}

std::vector<UIWindow *> UIWindowManager::group(std::string_view Group) const {
    std::vector<UIWindow *> Result;
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> const &Window: Instances) {
            if (Window && Window->schema().Group == Group) {
                Result.push_back(Window.get());
            }
        }
    }
    return Result;
}

std::vector<UIWindow *> UIWindowManager::byTag(std::string_view Tag) const {
    std::vector<UIWindow *> Result;
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> const &Window: Instances) {
            if (!Window) {
                continue;
            }
            for (std::string const &WindowTag: Window->schema().Tags) {
                if (WindowTag == Tag) {
                    Result.push_back(Window.get());
                    break;
                }
            }
        }
    }
    return Result;
}

std::vector<UIWindow *> UIWindowManager::orderedWindows() const {
    std::vector<UIWindow *> Result;
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> const &Window: Instances) {
            if (Window && Window->StateValue != EWindowState::Closed &&
                Window->StateValue != EWindowState::Destroyed) {
                Result.push_back(Window.get());
            }
        }
    }
    std::sort(Result.begin(),
              Result.end(),
              [](UIWindow const* A, UIWindow const* B) noexcept {
                  uint8_t const LayerA = static_cast<uint8_t>(A->layer());
                  uint8_t const LayerB = static_cast<uint8_t>(B->layer());
                  if (LayerA != LayerB)
                      return LayerA > LayerB;
                  if (A->zorder() != B->zorder())
                      return A->zorder() > B->zorder();
                  return A->createSequence() > B->createSequence(); // 后创建者在上(§1.4)
              });
    return Result;
}

size_t UIWindowManager::windowCount() const noexcept {
    size_t Count = 0;
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        Count += Instances.size();
    }
    return Count;
}

EWindowLayer UIWindowManager::computeLayer(UIWindow const &Window) const noexcept {
    return Window.layer(); // §1.4: 由窗口自身状态推导(类型/模态/置顶)
}

void UIWindowManager::layoutSave(std::string_view Profile) {
    std::unordered_map<std::string, WindowGeometry> &ProfileCache = LayoutCache[std::string(Profile)];
    ProfileCache.clear();
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> const &Window: Instances) {
            if (!Window || !Window->schema().RestoreGeometry ||
                Window->schema().LayoutProfile != Profile) {
                continue;
            }
            std::string const CacheKey = std::string(Window->key());
            ProfileCache[CacheKey]     = {
                Window->position(),
                Window->size(),
                Window->isMaximizedState()
            };
        }
    }
}

void UIWindowManager::layoutRestore(std::string_view Profile) {
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> const &Window: Instances) {
            if (Window) {
                restoreGeometryFor(*Window, Profile);
            }
        }
    }
}

void UIWindowManager::flushDestroyed() {
    if (Flushing) {
        return;
    }
    Flushing                                      = true;
    std::vector<std::unique_ptr<UIWindow> > Batch = std::move(PendingDestroy);
    Batch.clear(); // 逆序析构: 帧末统一释放(§1.1)
    Flushing = false;
}

bool UIWindowManager::isAlive(UIWindow const* Window) const noexcept {
    if (!Window) {
        return false;
    }
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> const &Instance: Instances) {
            if (Instance.get() == Window) {
                return true;
            }
        }
    }
    return false;
}

void UIWindowManager::minimizeAllOthersFor(UIWindow &ExclusiveWindow) {
    for (auto const &[Key, Instances]: Windows) {
        (void) Key;
        for (std::unique_ptr<UIWindow> const &Window: Instances) {
            if (!Window || Window.get() == &ExclusiveWindow) {
                continue;
            }
            if (Window->layer() == EWindowLayer::Normal && Window->isShown()) {
                minimize(*Window);
                ExclusiveWindow.MinimizedByExclusive.push_back(Window.get());
            }
        }
    }
}

void UIWindowManager::restoreMinimizedFor(UIWindow &ExclusiveWindow) {
    for (UIWindow* Window: ExclusiveWindow.MinimizedByExclusive) {
        if (Window && Window->state() == EWindowState::Minimized) {
            restore(*Window);
        }
    }
    ExclusiveWindow.MinimizedByExclusive.clear();
}

void UIWindowManager::detachFromParent(UIWindow &Window) noexcept {
    if (!Window.ParentWindow) {
        return;
    }
    UIWindow* Parent = Window.ParentWindow;
    std::erase(Parent->ChildWindows, &Window);
    std::erase(Parent->OwnedWindows, &Window);
    Window.ParentWindow = nullptr;
}

void UIWindowManager::queueDestroy(UIWindow &Window) {
    auto It = Windows.find(std::string(Window.key()));
    if (It == Windows.end()) {
        return;
    }
    for (size_t Index = 0; Index < It->second.size(); ++Index) {
        if (It->second[Index].get() == &Window) {
            Window.StateValue = EWindowState::Destroyed;
            PendingDestroy.push_back(std::move(It->second[Index]));
            It->second.erase(It->second.begin() + static_cast<std::ptrdiff_t>(Index));
            break;
        }
    }
}

void UIWindowManager::saveGeometry(UIWindow const &Window) {
    if (!Window.schema().RestoreGeometry || Window.schema().LayoutProfile.empty()) {
        return;
    }
    // 几何缓存按窗口 key 记录(同一 key 的实例共享几何, §1.8).
    LayoutCache[Window.schema().LayoutProfile][std::string(Window.key())] =
        {Window.position(), Window.size(), Window.isMaximizedState()};
}

bool UIWindowManager::restoreGeometryFor(UIWindow &Window, std::string_view Profile) {
    std::string const ProfileKey =
        Profile.empty() ? Window.schema().LayoutProfile : std::string(Profile);
    if (!Window.schema().RestoreGeometry || ProfileKey.empty()) {
        return false;
    }
    auto ProfileIt = LayoutCache.find(ProfileKey);
    if (ProfileIt == LayoutCache.end()) {
        return false;
    }
    std::string const CacheKey   = std::string(Window.key());
    auto              GeometryIt = ProfileIt->second.find(CacheKey);
    if (GeometryIt == ProfileIt->second.end()) {
        return false;
    }
    Window.setPosition(GeometryIt->second.Position);
    Window.setSize(GeometryIt->second.SizeValue);
    if (GeometryIt->second.Maximized && Window.StateValue == EWindowState::Created) {
        Window.StateValue = EWindowState::Maximized;
    }
    return true;
}

bool UIWindowManager::emitEvent(UIWindow &Window, EWindowEvent Event) {
    bool const Allowed = Window.fireEvent(Event);
    OnWindowEvent(Window, Event);
    return Allowed;
}
} // namespace caelum::ui
