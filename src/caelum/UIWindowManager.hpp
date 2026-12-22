// UIWindowManager.hpp — 多窗口管理(补充方案 §1).
//
// 职责: 窗口注册表(key → 实例)、打开/关闭/显示生命周期状态机、
// Z 序三元组 (Layer, ZOrder, CreateSeq)、子窗口/持有窗口级联、
// 独占最小化与恢复、会话布局缓存。全局激活仲裁在 UIApplication
// (需要跨窗口用户手势上下文), 本类只维护 ActiveWindow 指针。
//
// 线程模型: 主线程禁锢(UI 数据禁锢 §15.3)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UIWindow.hpp>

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

struct UIOpenOptions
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

class PICTOR_CORE_API UIWindowManager
{
public:
    UIWindowManager() = default;
    ~UIWindowManager();

    UIWindowManager(UIWindowManager const&) = delete;
    UIWindowManager& operator=(UIWindowManager const&) = delete;

    // ---- 加载与打开 ----
    // 加载窗口文件(不显示): 解析 schema + root, 决议 key(§1.3), 进入注册表.
    std::expected<UIWindow*, std::string> load(std::string_view Path,
                                               std::string_view Workspace = {});
    // 按 key 或文件路径打开(缺省模式见 schema.open_mode_default);
    // Singleton 命中已有实例 → 注入参数并返回之(不新建)。
    std::expected<UIWindow*, std::string> open(std::string_view KeyOrPath,
                                               UIOpenOptions const& Options = {});
    // 清单注册: key → 文件路径(open 按 key 打开时使用).
    void declareWindow(std::string_view Key, std::string_view File);

    // ---- 生命周期(close 走 on_close 可被拒绝; destroy 强制) ----
    bool close(UIWindow& Window, bool Force = false);
    void destroy(UIWindow& Window);
    void show(UIWindow& Window);
    void hide(UIWindow& Window);
    void minimize(UIWindow& Window);
    void maximize(UIWindow& Window);
    void restore(UIWindow& Window);
    void restack(UIWindow& Window, int32_t Zorder);

    // ---- 激活(指针由 UIApplication 仲裁后调用) ----
    void setActive(UIWindow* Window) noexcept { ActiveWindow = Window; }
    [[nodiscard]] UIWindow* activeWindow() const noexcept { return ActiveWindow; }

    // ---- 查询 ----
    [[nodiscard]] UIWindow* find(std::string_view Key, uint32_t Instance = 0) const noexcept;
    [[nodiscard]] std::vector<UIWindow*> group(std::string_view Group) const;
    [[nodiscard]] std::vector<UIWindow*> byTag(std::string_view Tag) const;
    [[nodiscard]] std::vector<UIWindow*> orderedWindows() const;  // (Layer,ZOrder,CreateSeq) 降序
    [[nodiscard]] size_t windowCount() const noexcept;
    // 指针存活查询(评审 P1-5): 上层缓存的窗口指针在帧末 flushDestroyed
    // 后须能校验是否仍存活(已入销毁队列/已释放 → false).
    [[nodiscard]] bool isAlive(UIWindow const* Window) const noexcept;

    // ---- 层级与几何 ----
    [[nodiscard]] EWindowLayer computeLayer(UIWindow const& Window) const noexcept;
    void moveWindow(UIWindow& Window, Point NewPosition);   // 触发 on_move

    // ---- 会话布局缓存(§1.8; 运行时数据, 内存态) ----
    void layoutSave(std::string_view Profile);
    void layoutRestore(std::string_view Profile);

    // ---- 帧末: 处理延迟销毁队列 ----
    void flushDestroyed();

    // ---- 事件钩子(由 UIApplication 接线: 内置 topic 广播等) ----
    Delegate<void(UIWindow&, EWindowEvent)> OnWindowEvent;   // 每次窗口事件后触发
    Delegate<void(UIWindow&)> OnWindowCreated;               // 实例创建(root 挂接完成)

private:
    struct WindowGeometry
    {
        Point Position{};
        Size SizeValue{};
        bool Maximized{false};
    };

    // 级联创建 schema 声明的子窗口/持有窗口(打开父窗口时; 防环).
    void openDeclaredChildren(UIWindow& Window);
    void minimizeAllOthersFor(UIWindow& ExclusiveWindow);
    void restoreMinimizedFor(UIWindow& ExclusiveWindow);
    void detachFromParent(UIWindow& Window) noexcept;
    void queueDestroy(UIWindow& Window);
    void saveGeometry(UIWindow const& Window);
    // Profile 为空 = 用窗口自身 layout_profile.
    bool restoreGeometryFor(UIWindow& Window, std::string_view Profile = {});
    // 触发窗口事件(经 UIHandlerRegistry)并广播钩子.
    bool emitEvent(UIWindow& Window, EWindowEvent Event);

    std::unordered_map<std::string, std::vector<std::unique_ptr<UIWindow>>> Windows;
    std::unordered_map<std::string, std::string> KeyToFile;   // 清单注册 key → 文件
    std::vector<std::unique_ptr<UIWindow>> PendingDestroy;
    std::unordered_map<std::string,
        std::unordered_map<std::string, WindowGeometry>> LayoutCache;  // profile → key → geometry
    std::unordered_set<std::string> CascadingFiles;   // 级联打开防环(§1.5)
    UIWindow* ActiveWindow{nullptr};
    uint64_t CreateSequenceCounter{0};
    bool Flushing{false};
};

} // namespace caelum::ui
