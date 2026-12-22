// UILoader.cpp — 表驱动加载执行链(B 方案 v2) + UI 值类型 fromAdt 特化.
//
// 加载为冷路径: 每字段一次函数指针间接 + fromAdt 标量转换, 成功路径零分配;
// 错误/告警路径才构造字符串。运行时热路径零接触。

#include <caelum/UILoader.hpp>

#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/CanvasPanel.hpp>
#include <caelum/widgets/FlexibleBox.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/StringId.hpp>
#include <caelum/widgets/TextWidget.hpp>
#include <caelum/widgets/UIWidgetRegistry.hpp>

#include <infra/serde/SerdeJsonEngine.hpp>

#include <array>
#include <fstream>
#include <optional>
#include <sstream>

namespace caelum::ui {
namespace {

// 名字 → 枚举 通用查找(冷路径).
template<class Enum>
std::expected<Enum, std::string> enumFromName(
    std::string_view Name, std::span<std::pair<std::string_view, Enum> const> Table) {
    for (auto const& [Key, Value] : Table) {
        if (Key == Name) {
            return Value;
        }
    }
    return std::unexpected("未知枚举名: " + std::string(Name));
}

// 数值数组 → 各分量(校验长度与标量类型).
template<size_t N>
std::expected<std::array<double, N>, std::string> numbersFrom(infra::SerdeADT const& Value) {
    if (!Value.isArray() || Value.asArray().size() != N) {
        return std::unexpected("期望 [" + std::to_string(N) + "] 数值数组");
    }
    std::array<double, N> Out{};
    for (size_t I = 0; I < N; ++I) {
        auto V = infra::fromAdt<double>(Value.asArray()[I]);
        if (!V) {
            return std::unexpected(V.error());
        }
        Out[I] = *V;
    }
    return Out;
}

// 对象中取指定键的可选值.
infra::SerdeADT const* objectKey(infra::SerdeADT const& Object, std::string_view Key) {
    if (!Object.isObject()) {
        return nullptr;
    }
    for (auto const& [K, V] : Object.asObject()) {
        if (K == Key) {
            return &V;
        }
    }
    return nullptr;
}

} // namespace
} // namespace caelum::ui

// ==================== UI 值类型 fromAdt 特化 ================================
// 特化必须位于模板所属的 infra 命名空间; 类型全限定; 助手经
// caelum::ui:: 限定访问(未命名命名空间成员同 TU 内可限定).

namespace infra {

template<>
std::expected<Vec2f, std::string> fromAdt<Vec2f>(SerdeADT const& Value) {
    auto N = caelum::ui::numbersFrom<2>(Value);
    if (!N) return std::unexpected(N.error());
    return Vec2f{static_cast<float>((*N)[0]), static_cast<float>((*N)[1])};
}

template<>
std::expected<LinearColor4D, std::string> fromAdt<LinearColor4D>(SerdeADT const& Value) {
    auto N = caelum::ui::numbersFrom<4>(Value);
    if (!N) return std::unexpected(N.error());
    return LinearColor4D{static_cast<float>((*N)[0]), static_cast<float>((*N)[1]),
                         static_cast<float>((*N)[2]), static_cast<float>((*N)[3])};
}

template<>
std::expected<caelum::Rect, std::string> fromAdt<caelum::Rect>(SerdeADT const& Value) {
    auto N = caelum::ui::numbersFrom<4>(Value);
    if (!N) return std::unexpected(N.error());
    return caelum::Rect{static_cast<float>((*N)[0]), static_cast<float>((*N)[1]),
                        static_cast<float>((*N)[2]), static_cast<float>((*N)[3])};
}

template<>
std::expected<caelum::EdgeInsets, std::string> fromAdt<caelum::EdgeInsets>(SerdeADT const& Value) {
    if (Value.isArray()) {
        auto N = caelum::ui::numbersFrom<4>(Value);
        if (!N) return std::unexpected(N.error());
        return caelum::EdgeInsets{static_cast<float>((*N)[0]), static_cast<float>((*N)[1]),
                                  static_cast<float>((*N)[2]), static_cast<float>((*N)[3])};
    }
    if (!Value.isObject()) return std::unexpected("期望 {l,t,r,b} 或 [l,t,r,b]");
    std::expected<double, std::string> L, T, R, B;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "l") L = fromAdt<double>(Item);
        else if (Key == "t") T = fromAdt<double>(Item);
        else if (Key == "r") R = fromAdt<double>(Item);
        else if (Key == "b") B = fromAdt<double>(Item);
    }
    if (!L || !T || !R || !B) return std::unexpected("边距字段缺失或类型错误");
    return caelum::EdgeInsets{static_cast<float>(*L), static_cast<float>(*T),
                              static_cast<float>(*R), static_cast<float>(*B)};
}

template<>
std::expected<caelum::ui::RenderTransform, std::string>
fromAdt<caelum::ui::RenderTransform>(SerdeADT const& Value) {
    if (!Value.isObject()) return std::unexpected("期望渲染变换对象");
    caelum::ui::RenderTransform Out;
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "scale")) {
        auto N = fromAdt<Vec2f>(*V); if (!N) return std::unexpected(N.error());
        Out.Scale = *N;
    }
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "rotation")) {
        auto N = fromAdt<double>(*V); if (!N) return std::unexpected(N.error());
        Out.Rotation = static_cast<float>(*N);
    }
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "translation")) {
        auto N = fromAdt<Vec2f>(*V); if (!N) return std::unexpected(N.error());
        Out.Translation = *N;
    }
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "pivot")) {
        auto N = fromAdt<Vec2f>(*V); if (!N) return std::unexpected(N.error());
        Out.Pivot = *N;
    }
    return Out;
}

// ---- 枚举特化(名字串; 全限定类型) ----

template<>
std::expected<caelum::ui::EVisibility, std::string>
fromAdt<caelum::ui::EVisibility>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EVisibility> Table[] = {
        {"visible", caelum::ui::EVisibility::Visible},
        {"hidden", caelum::ui::EVisibility::Hidden},
        {"collapsed", caelum::ui::EVisibility::Collapsed},
    };
    return caelum::ui::enumFromName<caelum::ui::EVisibility>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EFlexDirection, std::string>
fromAdt<caelum::ui::EFlexDirection>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EFlexDirection> Table[] = {
        {"row", caelum::ui::EFlexDirection::Row},
        {"rowReverse", caelum::ui::EFlexDirection::RowReverse},
        {"column", caelum::ui::EFlexDirection::Column},
        {"columnReverse", caelum::ui::EFlexDirection::ColumnReverse},
    };
    return caelum::ui::enumFromName<caelum::ui::EFlexDirection>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EMainAxisAlignment, std::string>
fromAdt<caelum::ui::EMainAxisAlignment>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EMainAxisAlignment> Table[] = {
        {"start", caelum::ui::EMainAxisAlignment::Start},
        {"center", caelum::ui::EMainAxisAlignment::Center},
        {"end", caelum::ui::EMainAxisAlignment::End},
        {"spaceBetween", caelum::ui::EMainAxisAlignment::SpaceBetween},
        {"spaceAround", caelum::ui::EMainAxisAlignment::SpaceAround},
        {"spaceEvenly", caelum::ui::EMainAxisAlignment::SpaceEvenly},
    };
    return caelum::ui::enumFromName<caelum::ui::EMainAxisAlignment>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::ECrossAxisAlignment, std::string>
fromAdt<caelum::ui::ECrossAxisAlignment>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ECrossAxisAlignment> Table[] = {
        {"start", caelum::ui::ECrossAxisAlignment::Start},
        {"center", caelum::ui::ECrossAxisAlignment::Center},
        {"end", caelum::ui::ECrossAxisAlignment::End},
        {"stretch", caelum::ui::ECrossAxisAlignment::Stretch},
    };
    return caelum::ui::enumFromName<caelum::ui::ECrossAxisAlignment>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EFlexOverflow, std::string>
fromAdt<caelum::ui::EFlexOverflow>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EFlexOverflow> Table[] = {
        {"clip", caelum::ui::EFlexOverflow::Clip},
        {"shrink", caelum::ui::EFlexOverflow::Shrink},
    };
    return caelum::ui::enumFromName<caelum::ui::EFlexOverflow>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EAlignment, std::string>
fromAdt<caelum::ui::EAlignment>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EAlignment> Table[] = {
        {"start", caelum::ui::EAlignment::Start},
        {"center", caelum::ui::EAlignment::Center},
        {"end", caelum::ui::EAlignment::End},
        {"fill", caelum::ui::EAlignment::Fill},
    };
    return caelum::ui::enumFromName<caelum::ui::EAlignment>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EImageFillMode, std::string>
fromAdt<caelum::ui::EImageFillMode>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EImageFillMode> Table[] = {
        {"stretch", caelum::ui::EImageFillMode::Stretch},
        {"repeat", caelum::ui::EImageFillMode::Repeat},
        {"center", caelum::ui::EImageFillMode::Center},
    };
    return caelum::ui::enumFromName<caelum::ui::EImageFillMode>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::LayoutPreset, std::string>
fromAdt<caelum::ui::LayoutPreset>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::LayoutPreset> Table[] = {
        {"topLeft", caelum::ui::LayoutPreset::TopLeft},
        {"topCenter", caelum::ui::LayoutPreset::TopCenter},
        {"topRight", caelum::ui::LayoutPreset::TopRight},
        {"centerLeft", caelum::ui::LayoutPreset::CenterLeft},
        {"center", caelum::ui::LayoutPreset::Center},
        {"centerRight", caelum::ui::LayoutPreset::CenterRight},
        {"bottomLeft", caelum::ui::LayoutPreset::BottomLeft},
        {"bottomCenter", caelum::ui::LayoutPreset::BottomCenter},
        {"bottomRight", caelum::ui::LayoutPreset::BottomRight},
        {"stretchTop", caelum::ui::LayoutPreset::StretchTop},
        {"stretchCenter", caelum::ui::LayoutPreset::StretchCenter},
        {"stretchBottom", caelum::ui::LayoutPreset::StretchBottom},
        {"stretchLeft", caelum::ui::LayoutPreset::StretchLeft},
        {"stretchMiddle", caelum::ui::LayoutPreset::StretchMiddle},
        {"stretchRight", caelum::ui::LayoutPreset::StretchRight},
        {"stretchAll", caelum::ui::LayoutPreset::StretchAll},
    };
    return caelum::ui::enumFromName<caelum::ui::LayoutPreset>(Value.asString(), Table);
}

} // namespace infra

namespace caelum::ui {
namespace {

// "tooltip": 悬停提示文本 → 驻留句柄(补充方案 §2.3).
std::string applyTooltip(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isString()) return "期望字符串";
    static_cast<Widget*>(Base)->setTooltip(intern(Value.asString()));
    return {};
}

// "cursor": 悬停光标名(补充方案 §2.3; 与 ECursorShape 映射).
std::string applyCursor(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isString()) return "期望枚举名字符串";
    struct Entry { std::string_view Name; ECursorShape Shape; };
    static constexpr Entry Table[] = {
        {"arrow", ECursorShape::Arrow},      {"default", ECursorShape::Arrow},
        {"ibeam", ECursorShape::IBeam},      {"text", ECursorShape::IBeam},
        {"hand", ECursorShape::Hand},        {"pointer", ECursorShape::Hand},
        {"resizeX", ECursorShape::ResizeX},  {"resizeH", ECursorShape::ResizeX},
        {"resizeY", ECursorShape::ResizeY},  {"resizeV", ECursorShape::ResizeY},
        {"move", ECursorShape::Move},        {"wait", ECursorShape::Wait},
        {"notAllowed", ECursorShape::NotAllowed}, {"none", ECursorShape::Arrow},
    };
    for (Entry const& E : Table) {
        if (E.Name == Value.asString()) {
            static_cast<Widget*>(Base)->setCursorShapeOverride(E.Shape);
            return {};
        }
    }
    return "未知光标名: " + Value.asString();
}

// "events": { "on_click": "handler_id", ... } → 控件事件处理器(补充方案 §2.3).
std::string applyWidgetEvents(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject()) return "期望 events 对象";
    auto* WidgetPtr = static_cast<Widget*>(Base);
    for (auto const& [Key, Item] : Value.asObject()) {
        std::optional<EWidgetEvent> Event = widgetEventFromName(Key);
        if (!Event) return "未知控件事件 \"" + std::string(Key) + "\"";
        if (!Item.isString()) return "事件 \"" + std::string(Key) + "\" 的值须为处理器 id 字符串";
        WidgetPtr->setWidgetHandler(*Event, intern(Item.asString()));
    }
    return {};
}

// 通用 Widget 字段(任意类型先应用; 与注册表的具体表互补).
inline constexpr std::array CommonWidgetFields = {
    field<Widget, &Widget::setVisibility>("visibility"),
    fieldValue<Widget, &Widget::setEnabled>("enabled"),
    field<Widget, &Widget::setOpacity>("opacity"),
    fieldValue<Widget, &Widget::setAcceptEvents>("acceptEvents"),
    fieldValue<Widget, &Widget::setFocusable>("focusable"),
    fieldValue<Widget, &Widget::setEnableOuterRender>("enableOuterRender"),
    fieldValue<Widget, &Widget::setRenderTransform>("renderTransform"),
    FieldSpec{"tooltip", &applyTooltip},
    FieldSpec{"cursor", &applyCursor},
    FieldSpec{"events", &applyWidgetEvents},
};

// ============================ 建树执行链 =====================================

struct BuildState {
    UILoadOptions const& Options;
    std::vector<std::string>& Warnings;
    size_t NodeCount = 0;
};

// 应用两张字段表(具体表优先, 通用表兜底); 两表都不认识的键 → 告警一次
// (前向兼容); setter 抛出的校验异常 → 转为告警(单字段失败不毁整棵树).
void applyFields(void* Base, infra::SerdeADT const& Object,
                 std::span<FieldSpec const> Specific, std::span<FieldSpec const> Common,
                 std::string const& Path, BuildState& State) {
    for (auto const& [Key, Value] : Object.asObject()) {
        // 结构键由调用方处理, 不参与字段表匹配.
        if (Key == "type" || Key == "id" || Key == "children" || Key == "slot") {
            continue;
        }
        FieldSpec const* Match = nullptr;
        for (FieldSpec const& Spec : Specific) {
            if (Spec.Name == Key) { Match = &Spec; break; }
        }
        if (!Match) {
            for (FieldSpec const& Spec : Common) {
                if (Spec.Name == Key) { Match = &Spec; break; }
            }
        }
        if (!Match) {
            State.Warnings.push_back(Path + "." + std::string(Key) + ": 未知字段(前向兼容, 已忽略)");
            continue;
        }
        try {
            std::string Error = Match->Apply(Base, Value);
            if (!Error.empty()) {
                State.Warnings.push_back(Path + "." + std::string(Key) + ": " + Error);
            }
        } catch (std::exception const& E) {
            State.Warnings.push_back(Path + "." + std::string(Key) + ": 字段校验失败: " + E.what());
        }
    }
}

// 递归建节点; 失败/降级返回 nullptr(不崩溃, §7.6).
std::unique_ptr<Widget> buildNode(infra::SerdeADT const& Object, std::string const& Path,
                                  size_t Depth, BuildState& State) {
    if (!Object.isObject()) {
        State.Warnings.push_back(Path + ": 节点须为对象");
        return nullptr;
    }
    if (++State.NodeCount > State.Options.MaxNodes) {
        State.Warnings.push_back(Path + ": 节点数超上限, 跳过");
        return nullptr;
    }
    if (Depth > State.Options.MaxDepth) {
        State.Warnings.push_back(Path + ": 树深超上限, 跳过");
        return nullptr;
    }
    infra::SerdeADT const* TypeValue = objectKey(Object, "type");
    if (!TypeValue || !TypeValue->isString()) {
        State.Warnings.push_back(Path + ": 缺少 \"type\"");
        return nullptr;
    }
    UIWidgetRegistry::TypeEntry const* Entry =
        UIWidgetRegistry::instance().find(TypeValue->asString());
    if (!Entry) {
        State.Warnings.push_back(Path + ": 未知控件类型 \"" + std::string(TypeValue->asString()) + "\"");
        return nullptr;
    }
    std::unique_ptr<Widget> WidgetPtr = Entry->Create();
    if (!WidgetPtr) {
        return nullptr;
    }

    // 结构键: id(先赋, 供字段错误路径可读).
    if (infra::SerdeADT const* IdValue = objectKey(Object, "id")) {
        if (IdValue->isString()) {
            WidgetPtr->setId(intern(IdValue->asString()));
        }
    }

    // 通用字段 → 类型字段(应用器触发失效传播, 未挂接状态安全).
    applyFields(WidgetPtr.get(), Object, Entry->Fields, CommonWidgetFields, Path, State);

    // children 递归(先建子后挂接; 挂接失败即丢弃并告警).
    // 插槽字段必须在挂接之后应用 —— 挂接前子控件的 slot() 尚不存在(空指针):
    // 顺序 = 建控件 → 应用控件字段 → 挂接(建 slot) → 用父类型插槽表应用 slot.
    if (infra::SerdeADT const* ChildrenValue = objectKey(Object, "children")) {
        if (ChildrenValue->isArray()) {
            size_t Index = 0;
            for (infra::SerdeADT const& ChildAdt : ChildrenValue->asArray()) {
                std::string const ChildPath = Path + ".children[" + std::to_string(Index++) + "]";
                std::unique_ptr<Widget> Child = buildNode(ChildAdt, ChildPath, Depth + 1, State);
                if (!Child) {
                    continue;
                }
                Widget* ChildPtr = Child.get();
                if (!WidgetPtr->attachChild(std::move(Child))) {
                    State.Warnings.push_back(Path + ": 叶子控件不接受子级, 子级已丢弃");
                    continue;
                }
                if (infra::SerdeADT const* SlotValue = objectKey(ChildAdt, "slot")) {
                    if (SlotValue->isObject() && ChildPtr->slot() && !Entry->SlotFields.empty()) {
                        applyFields(ChildPtr->slot(), *SlotValue, Entry->SlotFields, {},
                                    ChildPath + ".slot", State);
                    }
                }
            }
        }
    }
    return WidgetPtr;
}

} // namespace

// ============================ 公开入口 ======================================

std::expected<UILoadResult, std::string> UILoader::load(infra::SerdeADT const& Adt,
                                                        UILoadOptions const& Options) {
    UILoadResult Result;
    BuildState State{Options, Result.Warnings};
    infra::SerdeADT const* RootValue = objectKey(Adt, "root");
    if (!RootValue || !RootValue->isObject()) {
        return std::unexpected("缺少 \"root\" 对象");
    }
    if (infra::SerdeADT const* Schema = objectKey(Adt, "schema")) {
        // 对象 = 窗口元数据(补充方案 §4): 由 UIWindowLoader 解析, 这里放行;
        // 字符串 = 旧版版本号(兼容 AssetBinding 的 "pictor.ui/1").
        if (Schema->isString() && Schema->asString() != "pictor.ui/1") {
            State.Warnings.push_back("schema: 未知版本 \"" + Schema->asString() + "\"");
        }
    }
    Result.Root = buildNode(*RootValue, "root", 0, State);
    if (!Result.Root) {
        return std::unexpected("root 节点加载失败(见告警)");
    }
    return Result;
}

std::expected<UILoadResult, std::string> UILoader::loadFile(std::string_view Path,
                                                            UILoadOptions const& Options) {
    std::ifstream File(std::string(Path), std::ios::binary);
    if (!File) {
        return std::unexpected("无法打开文件: " + std::string(Path));
    }
    std::ostringstream Buffer;
    Buffer << File.rdbuf();
    infra::SerdeADT Adt;
    try {
        infra::SerdeJsonEngine Engine;   // 纯头文件, 不拖入 INI/TOML 引擎
        Adt = Engine.parse(Buffer.str());
    } catch (std::exception const& E) {
        return std::unexpected(std::string("JSON 解析失败: ") + E.what());
    }
    return load(Adt, Options);
}

} // namespace caelum::ui
