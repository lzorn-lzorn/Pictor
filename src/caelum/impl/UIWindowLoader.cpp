// UIWindowLoader.cpp — 窗口文件解析(schema 字段表 + root 建树)+ 窗口域
// 枚举 fromAdt 特化(名字串 ↔ 枚举, 反射约定: json 必须与这些表一致).

#include <caelum/UIWindowLoader.hpp>

#include <caelum/widgets/UIFieldTable.hpp>
#include <caelum/widgets/UIWidgetRegistry.hpp>

#include <infra/serde/SerdeJsonEngine.hpp>

#include <array>
#include <fstream>
#include <sstream>
#include <utility>

namespace caelum::ui {
namespace {

// 名字 → 枚举 通用查找(冷路径).
template<class Enum>
std::expected<Enum, std::string> enumFromName(
    std::string_view Name, std::span<std::pair<std::string_view, Enum> const> Table) {
    for (auto const& [Key, Value] : Table)
    {
        if (Key == Name)
        {
            return Value;
        }
    }
    return std::unexpected("未知枚举名: " + std::string(Name));
}

// 对象中取指定键的可选值.
infra::SerdeADT const* objectKey(infra::SerdeADT const& Object, std::string_view Key) {
    if (!Object.isObject())
    {
        return nullptr;
    }
    for (auto const& [K, V] : Object.asObject())
    {
        if (K == Key)
        {
            return &V;
        }
    }
    return nullptr;
}

// ============================ 复合字段应用器 ================================

// "events": { "on_close": "handler_id", ... } → schema.EventHandlers.
std::string applyWindowEvents(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject())
    {
        return "期望 events 对象";
    }
    auto* Schema = static_cast<UIWindowSchema*>(Base);
    for (auto const& [Key, Item] : Value.asObject())
    {
        std::optional<EWindowEvent> Event = windowEventFromName(Key);
        if (!Event)
        {
            return "未知窗口事件 \"" + std::string(Key) + "\"";
        }
        if (!Item.isString())
        {
            return "事件 \"" + std::string(Key) + "\" 的值须为处理器 id 字符串";
        }
        Schema->setEventHandler(*Event, intern(Item.asString()));
    }
    return {};
}

// "audio": { bus, policy, duck_volume, priority, device, muted, volume }.
std::string applyAudioConfig(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject())
    {
        return "期望 audio 对象";
    }
    UIAudioConfig Config;
    for (auto const& [Key, Item] : Value.asObject())
    {
        if (Key == "bus")
        {
            auto V = infra::fromAdt<std::string>(Item);
            if (!V) return V.error();
            Config.Bus = std::move(*V);
        }
        else if (Key == "policy")
        {
            auto V = infra::fromAdt<EAudioPolicy>(Item);
            if (!V) return V.error();
            Config.Policy = *V;
        }
        else if (Key == "duck-volume" || Key == "duck_volume")
        {
            auto V = infra::fromAdt<double>(Item);
            if (!V) return V.error();
            Config.DuckVolume = static_cast<float>(*V);
        }
        else if (Key == "priority")
        {
            auto V = infra::fromAdt<int32_t>(Item);
            if (!V) return V.error();
            Config.Priority = *V;
        }
        else if (Key == "device")
        {
            auto V = infra::fromAdt<std::string>(Item);
            if (!V) return V.error();
            Config.Device = std::move(*V);
        }
        else if (Key == "muted")
        {
            auto V = infra::fromAdt<bool>(Item);
            if (!V) return V.error();
            Config.Muted = *V;
        }
        else if (Key == "volume")
        {
            auto V = infra::fromAdt<double>(Item);
            if (!V) return V.error();
            Config.Volume = static_cast<float>(*V);
        }
    }
    static_cast<UIWindowSchema*>(Base)->setAudio(std::move(Config));
    return {};
}

// 字符串数组字段(tags / accepts_drop / child_windows / owned_windows).
template<void (UIWindowSchema::*Setter)(std::vector<std::string>)>
std::string applyStringList(void* Base, infra::SerdeADT const& Value) {
    auto List = infra::fromAdt<std::vector<std::string>>(Value);
    if (!List)
    {
        return List.error();
    }
    (static_cast<UIWindowSchema*>(Base)->*Setter)(std::move(*List));
    return {};
}

// "hittest-area": false | { "drag": [[x,y,w,h],...], "resize-border": N }.
//   * 缺省(未写)   → 整个窗口普通区域(HitTestable 保持 true);
//   * false        → 整个窗口不命中(HitTestable = false, 穿透语义);
//   * 对象         → 显式拖动区域 + resize 边框带(窗口本地坐标).
std::string applyHitTestArea(void* Base, infra::SerdeADT const& Value) {
    auto* Schema = static_cast<UIWindowSchema*>(Base);
    Schema->HitTestAreaSpecified = true;
    if (Value.isBool())
    {
        if (!Value.asBool())
        {
            Schema->HitTestDisabled = true;
        }
        return {};
    }
    if (!Value.isObject())
    {
        return "期望 bool 或 { \"drag\", \"resize-border\" } 对象";
    }
    infra::WindowHitTestArea Area;
    for (auto const& [Key, Item] : Value.asObject())
    {
        if (Key == "drag")
        {
            if (!Item.isArray())
            {
                return "hittest-area.drag: 期望矩形数组 [[x,y,w,h], ...]";
            }
            for (infra::SerdeADT const& RectAdt : Item.asArray())
            {
                if (!RectAdt.isArray() || RectAdt.asArray().size() != 4)
                {
                    return "hittest-area.drag: 每项须为 [x, y, w, h]";
                }
                Area.DragAreas.push_back(infra::Rectangle{
                    static_cast<int32_t>(RectAdt.asArray()[0].asDouble()),
                    static_cast<int32_t>(RectAdt.asArray()[1].asDouble()),
                    static_cast<int32_t>(RectAdt.asArray()[2].asDouble()),
                    static_cast<int32_t>(RectAdt.asArray()[3].asDouble())});
            }
        }
        else if (Key == "resize-border" || Key == "resize_border")
        {
            auto Border = infra::fromAdt<int64_t>(Item);
            if (!Border || *Border < 0)
            {
                return "hittest-area.resize-border: 期望非负整数";
            }
            Area.ResizeBorder = static_cast<uint32_t>(*Border);
        }
        else
        {
            return "hittest-area: 未知键 \"" + std::string(Key) + "\"";
        }
    }
    Schema->HitTestArea = std::move(Area);
    return {};
}

// ============================ schema 字段表 =================================
// 规范键 kebab-case("always-on-top"); 旧 snake_case 键保留兼容(别名直达).

inline constexpr std::array UIWindowSchemaFields = {
    // 身份与注册
    fieldValue<UIWindowSchema, &UIWindowSchema::setKey>("key"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setTitle>("title"),
    field<UIWindowSchema, &UIWindowSchema::setWindowType>("window-type"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setSingleton>("singleton"),
    field<UIWindowSchema, &UIWindowSchema::setOpenModeDefault>("open-mode-default"),
    field<UIWindowSchema, &UIWindowSchema::setLifetime>("lifetime"),
    // 几何
    field<UIWindowSchema, &UIWindowSchema::setSize>("size"),
    field<UIWindowSchema, &UIWindowSchema::setPosition>("position"),
    field<UIWindowSchema, &UIWindowSchema::setMinSize>("min-size"),
    field<UIWindowSchema, &UIWindowSchema::setMaxSize>("max-size"),
    field<UIWindowSchema, &UIWindowSchema::setZorder>("zorder"),
    field<UIWindowSchema, &UIWindowSchema::setMonitor>("monitor"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setRestoreGeometry>("restore-geometry"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setLayoutProfile>("layout-profile"),
    // 外观与状态
    fieldValue<UIWindowSchema, &UIWindowSchema::setMinimizable>("minimizable"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setMaximizable>("maximizable"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setFullscreen>("fullscreen"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setResizable>("resizable"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setMoveable>("moveable"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setModal>("modal"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setClosable>("closable"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setFocusable>("focusable"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setActive>("active"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setAlwaysOnTop>("always-on-top"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setTransparent>("transparent"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setVisible>("visible"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setDecorated>("decorated"),
    field<UIWindowSchema, &UIWindowSchema::setShowAnimation>("show-animation"),
    field<UIWindowSchema, &UIWindowSchema::setHideAnimation>("hide-animation"),
    field<UIWindowSchema, &UIWindowSchema::setAnimationDuration>("animation-duration"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setActivateOnShow>("activate-on-show"),
    // 外观(数据型)
    fieldValue<UIWindowSchema, &UIWindowSchema::setOpacity>("opacity"),
    field<UIWindowSchema, &UIWindowSchema::setAspectRatio>("aspect-ratio"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setIcon>("icon"),
    // 层级与互斥
    fieldValue<UIWindowSchema, &UIWindowSchema::setGroup>("group"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setExclusive>("exclusive"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setWorkspaceLock>("workspace-lock"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setHitTestable>("hit-testable"),
    // 焦点
    field<UIWindowSchema, &UIWindowSchema::setFocusPolicy>("focus-policy"),
    field<UIWindowSchema, &UIWindowSchema::setActivationPolicy>("activation-policy"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setRestoreFocus>("restore-focus"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setTabCycle>("tab-cycle"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setCloseOnEscape>("close-on-escape"),
    // 媒体
    fieldValue<UIWindowSchema, &UIWindowSchema::setFullscreenGroup>("fullscreen-group"),
    field<UIWindowSchema, &UIWindowSchema::setMediaKeysScope>("media-keys-scope"),
    // 子窗口
    fieldValue<UIWindowSchema, &UIWindowSchema::setWorkspace>("workspace"),
    field<UIWindowSchema, &UIWindowSchema::setChildDefaultPosition>("child-default-position"),
    field<UIWindowSchema, &UIWindowSchema::setOwnedDefaultPosition>("owned-default-position"),
    field<UIWindowSchema, &UIWindowSchema::setChildrenLayout>("children-layout"),
    // 复合字段
    FieldSpec{"audio", &applyAudioConfig},
    FieldSpec{"events", &applyWindowEvents},
    FieldSpec{"hittest-area", &applyHitTestArea},
    FieldSpec{"tags", &applyStringList<&UIWindowSchema::setTags>},
    FieldSpec{"accepts-drop", &applyStringList<&UIWindowSchema::setAcceptsDrop>},
    FieldSpec{"child-windows", &applyStringList<&UIWindowSchema::setChildWindows>},
    FieldSpec{"owned-windows", &applyStringList<&UIWindowSchema::setOwnedWindows>},
    // ---- 旧 snake_case 键(兼容别名) ----
    field<UIWindowSchema, &UIWindowSchema::setWindowType>("window_type"),
    field<UIWindowSchema, &UIWindowSchema::setOpenModeDefault>("open_mode_default"),
    field<UIWindowSchema, &UIWindowSchema::setMinSize>("min_size"),
    field<UIWindowSchema, &UIWindowSchema::setMaxSize>("max_size"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setRestoreGeometry>("restore_geometry"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setLayoutProfile>("layout_profile"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setAlwaysOnTop>("always_on_top"),
    field<UIWindowSchema, &UIWindowSchema::setShowAnimation>("show_animation"),
    field<UIWindowSchema, &UIWindowSchema::setHideAnimation>("hide_animation"),
    field<UIWindowSchema, &UIWindowSchema::setAnimationDuration>("animation_duration"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setActivateOnShow>("activate_on_show"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setWorkspaceLock>("workspace_lock"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setHitTestable>("hit_testable"),
    field<UIWindowSchema, &UIWindowSchema::setFocusPolicy>("focus_policy"),
    field<UIWindowSchema, &UIWindowSchema::setActivationPolicy>("activation_policy"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setRestoreFocus>("restore_focus"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setTabCycle>("tab_cycle"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setCloseOnEscape>("close_on_escape"),
    fieldValue<UIWindowSchema, &UIWindowSchema::setFullscreenGroup>("fullscreen_group"),
    field<UIWindowSchema, &UIWindowSchema::setMediaKeysScope>("media_keys_scope"),
    field<UIWindowSchema, &UIWindowSchema::setChildDefaultPosition>("child_default_position"),
    field<UIWindowSchema, &UIWindowSchema::setOwnedDefaultPosition>("owned_default_position"),
    field<UIWindowSchema, &UIWindowSchema::setChildrenLayout>("children_layout"),
    FieldSpec{"accepts_drop", &applyStringList<&UIWindowSchema::setAcceptsDrop>},
    FieldSpec{"child_windows", &applyStringList<&UIWindowSchema::setChildWindows>},
    FieldSpec{"owned_windows", &applyStringList<&UIWindowSchema::setOwnedWindows>},
};

// 按名字串应用 schema 字段(未知字段告警, 前向兼容).
void applySchemaFields(UIWindowSchema& Schema, infra::SerdeADT const& Object,
                       std::string const& Path, std::vector<std::string>& Warnings) {
    for (auto const& [Key, Value] : Object.asObject())
    {
        FieldSpec const* Match = nullptr;
        for (FieldSpec const& Spec : UIWindowSchemaFields)
        {
            if (Spec.Name == Key)
            {
                Match = &Spec;
                break;
            }
        }
        if (!Match)
        {
            Warnings.push_back(Path + "." + std::string(Key) + ": 未知字段(前向兼容, 已忽略)");
            continue;
        }
        std::string Error = Match->Apply(&Schema, Value);
        if (!Error.empty())
        {
            Warnings.push_back(Path + "." + std::string(Key) + ": " + Error);
        }
    }
}

} // namespace
} // namespace caelum::ui

// ==================== 窗口域枚举 fromAdt 特化 ==============================
// 特化必须位于模板所属的 infra 命名空间; 枚举值 PascalCase(与补充方案
// json 示例一致)。

namespace infra {

template<>
std::expected<caelum::ui::EWindowType, std::string>
fromAdt<caelum::ui::EWindowType>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EWindowType> Table[] = {
        {"Normal", caelum::ui::EWindowType::Normal},
        {"Dialog", caelum::ui::EWindowType::Dialog},
        {"Popup", caelum::ui::EWindowType::Popup},
        {"Tooltip", caelum::ui::EWindowType::Tooltip},
    };
    return caelum::ui::enumFromName<caelum::ui::EWindowType>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EWindowLifetime, std::string>
fromAdt<caelum::ui::EWindowLifetime>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EWindowLifetime> Table[] = {
        {"Persistent", caelum::ui::EWindowLifetime::Persistent},
        {"Transient", caelum::ui::EWindowLifetime::Transient},
    };
    return caelum::ui::enumFromName<caelum::ui::EWindowLifetime>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EOpenMode, std::string>
fromAdt<caelum::ui::EOpenMode>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EOpenMode> Table[] = {
        {"New", caelum::ui::EOpenMode::New},
        {"Singleton", caelum::ui::EOpenMode::Singleton},
        {"Reuse", caelum::ui::EOpenMode::Reuse},
    };
    return caelum::ui::enumFromName<caelum::ui::EOpenMode>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EWindowAnimation, std::string>
fromAdt<caelum::ui::EWindowAnimation>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EWindowAnimation> Table[] = {
        {"None", caelum::ui::EWindowAnimation::None},
        {"Fade", caelum::ui::EWindowAnimation::Fade},
        {"Slide", caelum::ui::EWindowAnimation::Slide},
        {"Scale", caelum::ui::EWindowAnimation::Scale},
    };
    return caelum::ui::enumFromName<caelum::ui::EWindowAnimation>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EFocusPolicy, std::string>
fromAdt<caelum::ui::EFocusPolicy>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EFocusPolicy> Table[] = {
        {"Click", caelum::ui::EFocusPolicy::Click},
        {"Hover", caelum::ui::EFocusPolicy::Hover},
        {"None", caelum::ui::EFocusPolicy::None},
    };
    return caelum::ui::enumFromName<caelum::ui::EFocusPolicy>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EActivationPolicy, std::string>
fromAdt<caelum::ui::EActivationPolicy>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EActivationPolicy> Table[] = {
        {"Always", caelum::ui::EActivationPolicy::Always},
        {"Auto", caelum::ui::EActivationPolicy::Auto},
        {"Never", caelum::ui::EActivationPolicy::Never},
    };
    return caelum::ui::enumFromName<caelum::ui::EActivationPolicy>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EChildrenLayout, std::string>
fromAdt<caelum::ui::EChildrenLayout>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EChildrenLayout> Table[] = {
        {"None", caelum::ui::EChildrenLayout::None},
        {"DontCare", caelum::ui::EChildrenLayout::DontCare},
        {"FlexHorizontalLeft", caelum::ui::EChildrenLayout::FlexHorizontalLeft},
        {"FlexHorizontalRight", caelum::ui::EChildrenLayout::FlexHorizontalRight},
        {"FlexVerticalTop", caelum::ui::EChildrenLayout::FlexVerticalTop},
        {"FlexVerticalBottom", caelum::ui::EChildrenLayout::FlexVerticalBottom},
        {"TilingHorizontalLeft", caelum::ui::EChildrenLayout::TilingHorizontalLeft},
        {"TilingHorizontalRight", caelum::ui::EChildrenLayout::TilingHorizontalRight},
        {"TilingVerticalTop", caelum::ui::EChildrenLayout::TilingVerticalTop},
        {"TilingVerticalBottom", caelum::ui::EChildrenLayout::TilingVerticalBottom},
    };
    return caelum::ui::enumFromName<caelum::ui::EChildrenLayout>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EAudioPolicy, std::string>
fromAdt<caelum::ui::EAudioPolicy>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EAudioPolicy> Table[] = {
        {"Concurrent", caelum::ui::EAudioPolicy::Concurrent},
        {"Auto", caelum::ui::EAudioPolicy::Auto},
        {"DuckOthers", caelum::ui::EAudioPolicy::DuckOthers},
        {"Exclusive", caelum::ui::EAudioPolicy::Exclusive},
    };
    return caelum::ui::enumFromName<caelum::ui::EAudioPolicy>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EMediaKeysScope, std::string>
fromAdt<caelum::ui::EMediaKeysScope>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EMediaKeysScope> Table[] = {
        {"Global", caelum::ui::EMediaKeysScope::Global},
        {"Focused", caelum::ui::EMediaKeysScope::Focused},
        {"None", caelum::ui::EMediaKeysScope::None},
    };
    return caelum::ui::enumFromName<caelum::ui::EMediaKeysScope>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EWindowRelationship, std::string>
fromAdt<caelum::ui::EWindowRelationship>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EWindowRelationship> Table[] = {
        {"Top", caelum::ui::EWindowRelationship::Top},
        {"Child", caelum::ui::EWindowRelationship::Child},
        {"Owned", caelum::ui::EWindowRelationship::Owned},
    };
    return caelum::ui::enumFromName<caelum::ui::EWindowRelationship>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EShortcutScope, std::string>
fromAdt<caelum::ui::EShortcutScope>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EShortcutScope> Table[] = {
        {"Global", caelum::ui::EShortcutScope::Global},
        {"Workspace", caelum::ui::EShortcutScope::Workspace},
        {"Window", caelum::ui::EShortcutScope::Window},
        {"Widget", caelum::ui::EShortcutScope::Widget},
    };
    return caelum::ui::enumFromName<caelum::ui::EShortcutScope>(Value.asString(), Table);
}

} // namespace infra

namespace caelum::ui {

// ============================ 公开入口 ======================================

std::expected<UIWindowLoadResult, std::string> UIWindowLoader::load(
    infra::SerdeADT const& Adt, UILoadOptions const& Options) {
    UIWindowLoadResult Result;
    if (!Adt.isObject())
    {
        return std::unexpected("窗口文件顶层须为对象");
    }

    // version: 数值; 缺省/未知 → 告警并按 1 处理(前向兼容).
    // 注意: JSON 引擎数值统一为 double, 必须经 fromAdt 整型转换而非 asInt.
    if (infra::SerdeADT const* Version = objectKey(Adt, "version"))
    {
        auto VersionNumber = infra::fromAdt<int64_t>(*Version);
        if (!VersionNumber)
        {
            Result.Warnings.push_back("version: " + VersionNumber.error() + "(按 1 处理)");
        }
        else if (*VersionNumber != 1)
        {
            Result.Warnings.push_back("version: 未知版本 " + std::to_string(*VersionNumber) +
                                      "(按 1 处理)");
        }
    }
    else
    {
        Result.Warnings.push_back("version: 缺失(按 1 处理)");
    }

    // schema: 窗口元数据对象.
    infra::SerdeADT const* SchemaAdt = objectKey(Adt, "schema");
    if (!SchemaAdt)
    {
        return std::unexpected("缺少 \"schema\" 对象");
    }
    if (!SchemaAdt->isObject())
    {
        return std::unexpected("\"schema\" 须为窗口元数据对象");
    }
    applySchemaFields(Result.Schema, *SchemaAdt, "schema", Result.Warnings);

    // root: 控件树(复用 UILoader; 其 schema 兼容已就位).
    auto Tree = UILoader::load(Adt, Options);
    if (!Tree)
    {
        return std::unexpected(Tree.error());
    }
    Result.Root = std::move(Tree->Root);
    for (std::string& Warning : Tree->Warnings)
    {
        Result.Warnings.push_back(std::move(Warning));
    }
    return Result;
}

std::expected<UIWindowLoadResult, std::string> UIWindowLoader::loadFile(
    std::string_view Path, UILoadOptions const& Options) {
    std::ifstream File(std::string(Path), std::ios::binary);
    if (!File)
    {
        return std::unexpected("无法打开文件: " + std::string(Path));
    }
    std::ostringstream Buffer;
    Buffer << File.rdbuf();
    infra::SerdeADT Adt;
    try
    {
        infra::SerdeJsonEngine Engine;
        Adt = Engine.parse(Buffer.str());
    }
    catch (std::exception const& E)
    {
        return std::unexpected(std::string("JSON 解析失败: ") + E.what());
    }
    return load(Adt, Options);
}

} // namespace caelum::ui
