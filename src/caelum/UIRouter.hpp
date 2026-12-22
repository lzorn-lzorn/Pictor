// UIRouter.hpp — 导航路由(补充方案 §3.1).
//
// 路由表位于工作区清单(§4): 路径模式 "/settings/:tab"( :param 单段、
// *rest 通配剩余段且必须末段), 最长前缀优先、同分按声明顺序。打开动作
// 经 OnOpenRoute 回调(由 UIApplication 接到 UIWindowManager), 参数注入
// 窗口上下文。深链 caelum://<path>?<query> 解析为导航。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UIWindow.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

using UIParamMap = std::map<std::string, std::string>;

struct UIRouteDesc
{
    std::string Path;                                   // "path": "/settings/:tab"
    std::string Window;                                 // "window": 窗口 key 或文件路径
    EOpenMode Mode{EOpenMode::New};                     // "mode"
    EWindowRelationship Relationship{EWindowRelationship::Top};  // "relationship"
    std::string Parent;                                 // "parent"
    std::map<std::string, std::string> Params;          // "params": 静态参数; 值 "{x}" = 路由变量
    bool History{true};                                 // "history"
    bool Activate{true};                                // "activate"
};

class PICTOR_CORE_API UIRouter
{
public:
    UIRouter() = default;

    // 注册路由; path 非法(:param 空段 / *rest 不在末段 / 完全重复)拒绝.
    bool registerRoute(UIRouteDesc Desc, std::string* ErrorOut = nullptr);

    // 导航: 匹配路由 → 解析参数 → OnOpenRoute 打开窗口; 命中进入历史栈.
    bool navigate(std::string_view Path, UIParamMap Params = {});

    // 深链: "caelum://settings/audio?tab=eq" → navigate("/settings/audio", {tab:eq}).
    bool navigateDeepLink(std::string_view DeepLink);

    // 历史栈(§3.1): 回退/前进按打开时记录的模式恢复.
    bool back();
    bool forward();

    [[nodiscard]] size_t historyDepth() const noexcept { return History.size(); }
    [[nodiscard]] bool canBack() const noexcept { return HistoryCursor > 0; }
    [[nodiscard]] bool canForward() const noexcept { return HistoryCursor + 1 < History.size(); }

    // 打开动作回调(由 UIApplication 接线; 单槽, 返回打开的窗口).
    std::function<UIWindow*(UIRouteDesc const&, UIParamMap const&)> OnOpenRoute;

private:
    struct HistoryEntry
    {
        size_t RouteIndex{0};
        std::string Path;
        UIParamMap Params;
    };

    // 匹配结果: 命中索引 + 段评分(最长前缀优先); 未命中返回空.
    [[nodiscard]] std::optional<size_t> matchRoute(std::string_view Path,
                                                   UIParamMap& OutParams) const;
    bool doOpen(size_t RouteIndex, UIParamMap const& Params, std::string_view Path,
                bool RecordHistory);

    std::vector<UIRouteDesc> Routes;
    std::vector<HistoryEntry> History;
    size_t HistoryCursor{0};
};

} // namespace caelum::ui
