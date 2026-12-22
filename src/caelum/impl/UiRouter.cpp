// UiRouter.cpp — 导航路由实现(补充方案 §3.1).
//
// 路径模式: 段 ':' + 名 = 参数段; '*' + 名 = 通配剩余段(必须末段);
// 评分 = 字面段 4 分、参数段 2 分、通配 1 分, 最高分优先, 同分按声明
// 顺序(最长前缀优先的量化实现)。深链 caelum://path?query 解析为导航。

#include <caelum/UiRouter.hpp>

#include <algorithm>

namespace caelum::ui {

namespace {

struct PathSegments
{
    std::vector<std::string> Segments;
    bool IsWildcard{false};   // 末段为 *rest 通配
    std::string WildcardName;
};

std::vector<std::string> splitSegments(std::string_view Path) {
    std::vector<std::string> Segments;
    size_t Start = 0;
    while (Start <= Path.size())
    {
        size_t const Slash = Path.find('/', Start);
        std::string_view const Segment =
            Path.substr(Start, Slash == std::string_view::npos ? std::string_view::npos
                                                               : Slash - Start);
        if (!Segment.empty())
        {
            Segments.emplace_back(Segment);
        }
        if (Slash == std::string_view::npos)
        {
            break;
        }
        Start = Slash + 1;
    }
    return Segments;
}

// 解析路由模式: ":param" 单段参数; "*rest" 通配且必须在末段.
bool parsePattern(std::string_view Path, PathSegments& Out, std::string& Error) {
    Out.Segments = splitSegments(Path);
    for (size_t Index = 0; Index < Out.Segments.size(); ++Index)
    {
        std::string const& Segment = Out.Segments[Index];
        if (Segment.starts_with('*'))
        {
            if (Index + 1 != Out.Segments.size())
            {
                Error = "通配段 * 必须位于末段";
                return false;
            }
            Out.IsWildcard = true;
            Out.WildcardName = Segment.substr(1);
            Out.Segments.pop_back();
        }
        else if (Segment.starts_with(':'))
        {
            if (Segment.size() < 2)
            {
                Error = "参数段须有名字(:name)";
                return false;
            }
        }
    }
    if (Out.Segments.empty() && !Out.IsWildcard)
    {
        Error = "路径模式为空";
        return false;
    }
    return true;
}

// 匹配: 命中返回评分, 未命中返回 -1.
int64_t matchPattern(PathSegments const& Pattern, std::vector<std::string> const& Input,
                     UiParamMap& OutParams) {
    size_t const PatternCount = Pattern.Segments.size();
    if (!Pattern.IsWildcard)
    {
        if (Input.size() != PatternCount)
        {
            return -1;
        }
        int64_t Score = 0;
        for (size_t Index = 0; Index < PatternCount; ++Index)
        {
            std::string const& Segment = Pattern.Segments[Index];
            if (Segment.starts_with(':'))
            {
                OutParams[Segment.substr(1)] = Input[Index];
                Score += 2;
            }
            else if (Segment == Input[Index])
            {
                Score += 4;
            }
            else
            {
                return -1;
            }
        }
        return Score;
    }
    // 通配: 前段全匹配, 剩余段并入通配参数.
    if (Input.size() < PatternCount)
    {
        return -1;
    }
    int64_t Score = 1;
    for (size_t Index = 0; Index < PatternCount; ++Index)
    {
        std::string const& Segment = Pattern.Segments[Index];
        if (Segment.starts_with(':'))
        {
            OutParams[Segment.substr(1)] = Input[Index];
            Score += 2;
        }
        else if (Segment == Input[Index])
        {
            Score += 4;
        }
        else
        {
            return -1;
        }
    }
    std::string Rest;
    for (size_t Index = PatternCount; Index < Input.size(); ++Index)
    {
        if (!Rest.empty())
        {
            Rest += '/';
        }
        Rest += Input[Index];
    }
    if (!Pattern.WildcardName.empty())
    {
        OutParams[Pattern.WildcardName] = Rest;
    }
    return Score;
}

// 深链: "caelum://settings/audio?tab=eq" → path + query.
bool splitDeepLink(std::string_view DeepLink, std::string& OutPath, UiParamMap& OutParams) {
    std::string Text(DeepLink);
    std::string_view Scheme("caelum://");
    if (!Text.starts_with(Scheme))
    {
        return false;
    }
    Text = Text.substr(Scheme.size());
    size_t const QueryPos = Text.find('?');
    OutPath = Text.substr(0, QueryPos);
    if (OutPath.empty())
    {
        OutPath = "/";
    }
    if (QueryPos != std::string::npos)
    {
        std::string_view Query = std::string_view(Text).substr(QueryPos + 1);
        size_t Start = 0;
        while (Start <= Query.size())
        {
            size_t const Amp = Query.find('&', Start);
            std::string_view const Pair =
                Query.substr(Start, Amp == std::string_view::npos ? std::string_view::npos
                                                                  : Amp - Start);
            size_t const Eq = Pair.find('=');
            if (Eq != std::string_view::npos)
            {
                OutParams[std::string(Pair.substr(0, Eq))] = std::string(Pair.substr(Eq + 1));
            }
            if (Amp == std::string_view::npos)
            {
                break;
            }
            Start = Amp + 1;
        }
    }
    return true;
}

} // namespace

bool UiRouter::registerRoute(UiRouteDesc Desc, std::string* ErrorOut)
{
    PathSegments Parsed;
    std::string Error;
    if (!parsePattern(Desc.Path, Parsed, Error))
    {
        if (ErrorOut)
        {
            *ErrorOut = "路径模式非法: " + Error;
        }
        return false;
    }
    // 完全相同的 path 重复 → 拒绝(§6).
    for (UiRouteDesc const& Existing : Routes)
    {
        if (Existing.Path == Desc.Path)
        {
            if (ErrorOut)
            {
                *ErrorOut = "路由重复注册: " + Desc.Path;
            }
            return false;
        }
    }
    Routes.push_back(std::move(Desc));
    return true;
}

std::optional<size_t> UiRouter::matchRoute(std::string_view Path, UiParamMap& OutParams) const
{
    std::vector<std::string> const Input = splitSegments(Path);
    size_t BestIndex = 0;
    int64_t BestScore = -1;
    bool Found = false;
    for (size_t Index = 0; Index < Routes.size(); ++Index)
    {
        PathSegments Parsed;
        std::string Error;
        if (!parsePattern(Routes[Index].Path, Parsed, Error))
        {
            continue;   // 注册期已拒绝; 防御.
        }
        UiParamMap Candidate;
        int64_t const Score = matchPattern(Parsed, Input, Candidate);
        if (Score < 0)
        {
            continue;
        }
        if (!Found || Score > BestScore)
        {
            Found = true;
            BestScore = Score;
            BestIndex = Index;
            OutParams = std::move(Candidate);
        }
    }
    if (!Found)
    {
        return std::nullopt;
    }
    return BestIndex;
}

bool UiRouter::doOpen(size_t RouteIndex, UiParamMap const& RouteParams,
                      std::string_view Path, bool RecordHistory)
{
    UiRouteDesc const& Desc = Routes[RouteIndex];
    // 参数映射: 静态值直接使用; "{x}" 取路由变量(§3.1).
    UiParamMap Params = Desc.Params;
    for (auto& [Key, Value] : Params)
    {
        if (Value.size() > 2 && Value.starts_with('{') && Value.ends_with('}'))
        {
            std::string const Variable = Value.substr(1, Value.size() - 2);
            auto It = RouteParams.find(Variable);
            Value = It != RouteParams.end() ? It->second : std::string();
        }
    }
    if (RecordHistory && Desc.History)
    {
        // 截断当前条目之后的历史(新导航分叉), 当前条目之后新条目入栈.
        if (HistoryCursor + 1 < History.size())
        {
            History.resize(HistoryCursor + 1);
        }
        History.push_back({RouteIndex, std::string(Path), Params});
        HistoryCursor = History.size() - 1;   // 光标指向当前条目
    }
    if (!OnOpenRoute)
    {
        return false;
    }
    UiWindow* const Opened = OnOpenRoute(Desc, Params);
    if (Opened)
    {
        Opened->setRoutePath(std::string(Path));   // 实际导航路径(非路由模式)
    }
    return Opened != nullptr;
}

bool UiRouter::navigate(std::string_view Path, UiParamMap Params)
{
    UiParamMap Matched;
    std::optional<size_t> const Index = matchRoute(Path, Matched);
    if (!Index)
    {
        return false;
    }
    for (auto& [Key, Value] : Params)
    {
        Matched[Key] = std::move(Value);   // 调用方显式参数覆盖路由变量
    }
    return doOpen(*Index, Matched, Path, /*RecordHistory*/ true);
}

bool UiRouter::navigateDeepLink(std::string_view DeepLink)
{
    std::string Path;
    UiParamMap Params;
    if (!splitDeepLink(DeepLink, Path, Params))
    {
        return false;
    }
    return navigate(Path, std::move(Params));
}

bool UiRouter::back()
{
    if (!canBack())
    {
        return false;
    }
    --HistoryCursor;
    HistoryEntry const& Entry = History[HistoryCursor];
    return doOpen(Entry.RouteIndex, Entry.Params, Entry.Path, /*RecordHistory*/ false);
}

bool UiRouter::forward()
{
    if (!canForward())
    {
        return false;
    }
    ++HistoryCursor;
    HistoryEntry const& Entry = History[HistoryCursor];
    return doOpen(Entry.RouteIndex, Entry.Params, Entry.Path, /*RecordHistory*/ false);
}

} // namespace caelum::ui
