// UiWindowManager.hpp — 多窗口管理(补充方案 §1).
//
// 职责: 窗口注册表(key → 实例)、打开/关闭/显示生命周期状态机、
// Z 序三元组 (Layer, ZOrder, CreateSeq)、子窗口/持有窗口级联、
// 独占最小化与恢复、会话布局缓存。全局激活仲裁在 UiApplication
// (需要跨窗口用户手势上下文), 本类只维护 ActiveWindow 指针。
//
// 线程模型: 主线程禁锢(UI 数据禁锢 §15.3)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UiWindow.hpp>

#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace caelum::ui {

struct UiOpenOptions
{
    // 缺省 = 按 schema.open_mode_default(§1.2); 显式给出则覆盖.
    std::optional<EOpenMode> Mode;
    std::map<std::string, std::string> Params;
    std::string ParentKey;                             // Child/Owned 的父/持有窗口 key
    EWindowRelationship Relationship{EWindowRelationship::Top};
    bool Activate{true};
    std::string RoutePath;                             // 路由注入(§3.1)
    std::string OpenerKey;
};

class PICTOR_CORE_API UiWindowManager
{
public:
    UiWindowManager() = default;
    ~UiWindowManager();

    UiWindowManager(UiWindowManager const&) = delete;
    UiWindowManager& operator=(UiWindowManager const&) = delete;

    // ---- 加载与打开 ----
    // 加载窗口文件(不显示): 解析 schema + root, 决议 key(§1.3), 进入注册表.
    std::expected<UiWindow*, std::string> load(std::string_view Path,
                                               std::string_view Workspace = {});
    // 按 key 或文件路径打开(缺省模式见 schema.open_mode_default);
    // Singleton 命中已有实例 → 注入参数并返回之(不新建)。
    std::expected<UiWindow*, std::string> open(std::string_view KeyOrPath,
                                               UiOpenOptions const& Options = {});
    // 清单注册: key → 文件路径(open 按 key 打开时使用).
    void declareWindow(std::string_view Key, std::string_view File);

    // ---- 生命周期(close 走 on_close 可被拒绝; destroy 强制) ----
    bool close(UiWindow& Window, bool Force = false);
    void destroy(UiWindow& Window);
    void show(UiWindow& Window);
    void hide(UiWindow& Window);
    void minimize(UiWindow& Window);
    void maximize(UiWindow& Window);
    void restore(UiWindow& Window);
    void restack(UiWindow& Window, int32_t Zorder);

    // ---- 激活(指针由 UiApplication 仲裁后调用) ----
    void setActive(UiWindow* Window) noexcept { ActiveWindow = Window; }
    [[nodiscard]] UiWindow* activeWindow() const noexcept { return ActiveWindow; }

    // ---- 查询 ----
    [[nodiscard]] UiWindow* find(std::string_view Key, uint32_t Instance = 0) const noexcept;
    [[nodiscard]] std::vector<UiWindow*> group(std::string_view Group) const;
    [[nodiscard]] std::vector<UiWindow*> byTag(std::string_view Tag) const;
    [[nodiscard]] std::vector<UiWindow*> orderedWindows() const;  // (Layer,ZOrder,CreateSeq) 降序
    [[nodiscard]] size_t windowCount() const noexcept;

    // ---- 层级与几何 ----
    [[nodiscard]] EWindowLayer computeLayer(UiWindow const& Window) const noexcept;
    void moveWindow(UiWindow& Window, Point NewPosition);   // 触发 on_move

    // ---- 会话布局缓存(§1.8; 运行时数据, 内存态) ----
    void layoutSave(std::string_view Profile);
    void layoutRestore(std::string_view Profile);

    // ---- 帧末: 处理延迟销毁队列 ----
    void flushDestroyed();

    // ---- 事件钩子(由 UiApplication 接线: 内置 topic 广播等) ----
    Delegate<void(UiWindow&, EWindowEvent)> OnWindowEvent;   // 每次窗口事件后触发
    Delegate<void(UiWindow&)> OnWindowCreated;               // 实例创建(root 挂接完成)

private:
    struct WindowGeometry
    {
        Point Position{};
        Size SizeValue{};
        bool Maximized{false};
    };

    // 级联创建 schema 声明的子窗口/持有窗口(打开父窗口时; 防环).
    void openDeclaredChildren(UiWindow& Window);
    void minimizeAllOthersFor(UiWindow& ExclusiveWindow);
    void restoreMinimizedFor(UiWindow& ExclusiveWindow);
    void detachFromParent(UiWindow& Window) noexcept;
    void queueDestroy(UiWindow& Window);
    void saveGeometry(UiWindow const& Window);
    // Profile 为空 = 用窗口自身 layout_profile.
    bool restoreGeometryFor(UiWindow& Window, std::string_view Profile = {});
    // 触发窗口事件(经 UiHandlerRegistry)并广播钩子.
    bool emitEvent(UiWindow& Window, EWindowEvent Event);

    std::unordered_map<std::string, std::vector<std::unique_ptr<UiWindow>>> Windows;
    std::unordered_map<std::string, std::string> KeyToFile;   // 清单注册 key → 文件
    std::vector<std::unique_ptr<UiWindow>> PendingDestroy;
    std::unordered_map<std::string,
        std::unordered_map<std::string, WindowGeometry>> LayoutCache;  // profile → key → geometry
    std::unordered_set<std::string> CascadingFiles;   // 级联打开防环(§1.5)
    UiWindow* ActiveWindow{nullptr};
    uint64_t CreateSequenceCounter{0};
    bool Flushing{false};
};

} // namespace caelum::ui
