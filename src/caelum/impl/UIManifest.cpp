// UIManifest.cpp — 工作区清单解析(补充方案 §4).
//
// kind="manifest" 与窗口文件区分; 字段解析手写(冷路径), 未知字段告警
// 前向兼容, 语法错误带字段路径。

#include <caelum/UIManifest.hpp>

#include <caelum/UIWindowLoader.hpp>

#include <infra/serde/SerdeJsonEngine.hpp>

#include <fstream>
#include <sstream>

namespace caelum::ui {

namespace {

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

std::string stringField(infra::SerdeADT const& Object, std::string_view Key,
                        std::string_view Default = {}) {
    infra::SerdeADT const* Value = objectKey(Object, Key);
    if (Value && Value->isString())
    {
        return Value->asString();
    }
    return std::string(Default);
}

bool boolField(infra::SerdeADT const& Object, std::string_view Key, bool Default) {
    infra::SerdeADT const* Value = objectKey(Object, Key);
    if (Value && Value->isBool())
    {
        return Value->asBool();
    }
    return Default;
}

// 解析 { "k": "v", ... } 参数映射(指针版, 键缺省 → 空表).
std::map<std::string, std::string> parseParams(infra::SerdeADT const* Value) {
    std::map<std::string, std::string> Params;
    if (!Value || !Value->isObject())
    {
        return Params;
    }
    for (auto const& [Key, Item] : Value->asObject())
    {
        if (Item.isString())
        {
            Params[Key] = Item.asString();
        }
    }
    return Params;
}

} // namespace

std::expected<UIManifest, std::string> parseManifestAdt(infra::SerdeADT const& Adt) {
    UIManifest Manifest;
    if (!Adt.isObject())
    {
        return std::unexpected("清单顶层须为对象");
    }
    if (infra::SerdeADT const* Kind = objectKey(Adt, "kind"))
    {
        if (!Kind->isString() || Kind->asString() != "manifest")
        {
            return std::unexpected("kind 须为 \"manifest\"(窗口文件缺省为 window)");
        }
    }
    else
    {
        return std::unexpected("缺少 \"kind\": \"manifest\"");
    }

    Manifest.Workspace = stringField(Adt, "workspace", ".");

    if (infra::SerdeADT const* Startup = objectKey(Adt, "startup_windows"))
    {
        if (!Startup->isArray())
        {
            Manifest.Warnings.push_back("startup_windows: 期望数组");
        }
        else
        {
            for (infra::SerdeADT const& Item : Startup->asArray())
            {
                if (!Item.isObject())
                {
                    Manifest.Warnings.push_back("startup_windows: 条目须为对象");
                    continue;
                }
                UIStartupWindowDesc Desc;
                Desc.Window = stringField(Item, "window");
                Desc.Params = parseParams(objectKey(Item, "params"));
                Desc.Activate = boolField(Item, "activate", true);
                if (Desc.Window.empty())
                {
                    Manifest.Warnings.push_back("startup_windows: 缺少 window 路径");
                    continue;
                }
                Manifest.StartupWindows.push_back(std::move(Desc));
            }
        }
    }

    if (infra::SerdeADT const* Decls = objectKey(Adt, "windows"))
    {
        if (!Decls->isArray())
        {
            Manifest.Warnings.push_back("windows: 期望数组");
        }
        else
        {
            for (infra::SerdeADT const& Item : Decls->asArray())
            {
                if (!Item.isObject())
                {
                    Manifest.Warnings.push_back("windows: 条目须为对象");
                    continue;
                }
                UIWindowDecl Decl;
                Decl.Key = stringField(Item, "key");
                Decl.File = stringField(Item, "file");
                Decl.Singleton = boolField(Item, "singleton", false);
                if (Decl.Key.empty() || Decl.File.empty())
                {
                    Manifest.Warnings.push_back("windows: key 与 file 均为必填");
                    continue;
                }
                Manifest.Windows.push_back(std::move(Decl));
            }
        }
    }

    if (infra::SerdeADT const* Routes = objectKey(Adt, "routes"))
    {
        if (!Routes->isArray())
        {
            Manifest.Warnings.push_back("routes: 期望数组");
        }
        else
        {
            for (infra::SerdeADT const& Item : Routes->asArray())
            {
                if (!Item.isObject())
                {
                    Manifest.Warnings.push_back("routes: 条目须为对象");
                    continue;
                }
                UIRouteDesc Desc;
                Desc.Path = stringField(Item, "path");
                Desc.Window = stringField(Item, "window");
                Desc.Parent = stringField(Item, "parent");
                Desc.History = boolField(Item, "history", true);
                Desc.Activate = boolField(Item, "activate", true);
                Desc.Params = parseParams(objectKey(Item, "params"));
                if (infra::SerdeADT const* Mode = objectKey(Item, "mode"))
                {
                    auto Converted = infra::fromAdt<EOpenMode>(*Mode);
                    if (Converted)
                    {
                        Desc.Mode = *Converted;
                    }
                    else
                    {
                        Manifest.Warnings.push_back("routes: mode " + Converted.error());
                    }
                }
                if (infra::SerdeADT const* Relationship = objectKey(Item, "relationship"))
                {
                    auto Converted = infra::fromAdt<EWindowRelationship>(*Relationship);
                    if (Converted)
                    {
                        Desc.Relationship = *Converted;
                    }
                    else
                    {
                        Manifest.Warnings.push_back("routes: relationship " + Converted.error());
                    }
                }
                if (Desc.Path.empty() || Desc.Window.empty())
                {
                    Manifest.Warnings.push_back("routes: path 与 window 均为必填");
                    continue;
                }
                Manifest.Routes.push_back(std::move(Desc));
            }
        }
    }

    if (infra::SerdeADT const* Shortcuts = objectKey(Adt, "shortcuts"))
    {
        if (!Shortcuts->isArray())
        {
            Manifest.Warnings.push_back("shortcuts: 期望数组");
        }
        else
        {
            for (infra::SerdeADT const& Item : Shortcuts->asArray())
            {
                if (!Item.isObject())
                {
                    Manifest.Warnings.push_back("shortcuts: 条目须为对象");
                    continue;
                }
                UIShortcutDesc Desc;
                Desc.Keys = stringField(Item, "keys");
                Desc.Command = stringField(Item, "command");
                Desc.Handler = stringField(Item, "handler");
                Desc.Window = stringField(Item, "window");
                Desc.Repeat = boolField(Item, "repeat", false);
                if (infra::SerdeADT const* Scope = objectKey(Item, "scope"))
                {
                    auto Converted = infra::fromAdt<EShortcutScope>(*Scope);
                    if (Converted)
                    {
                        Desc.Scope = *Converted;
                    }
                    else
                    {
                        Manifest.Warnings.push_back("shortcuts: scope " + Converted.error());
                    }
                }
                Manifest.Shortcuts.push_back(std::move(Desc));
            }
        }
    }

    if (infra::SerdeADT const* Buses = objectKey(Adt, "buses"))
    {
        if (Buses->isObject())
        {
            if (infra::SerdeADT const* Audio = objectKey(*Buses, "audio"))
            {
                if (!Audio->isArray())
                {
                    Manifest.Warnings.push_back("buses.audio: 期望数组");
                }
                else
                {
                    for (infra::SerdeADT const& Item : Audio->asArray())
                    {
                        if (!Item.isObject())
                        {
                            Manifest.Warnings.push_back("buses.audio: 条目须为对象");
                            continue;
                        }
                        UIAudioBusDesc Desc;
                        Desc.Id = stringField(Item, "id");
                        Desc.Parent = stringField(Item, "parent");
                        if (infra::SerdeADT const* Volume = objectKey(Item, "volume"))
                        {
                            if (Volume->isNumber())
                            {
                                Desc.Volume = static_cast<float>(Volume->asDouble());
                            }
                        }
                        Manifest.Buses.push_back(std::move(Desc));
                    }
                }
            }
        }
    }
    return Manifest;
}

std::expected<UIManifest, std::string> parseManifestFile(std::string_view Path) {
    std::ifstream File(std::string(Path), std::ios::binary);
    if (!File)
    {
        return std::unexpected("无法打开清单文件: " + std::string(Path));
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
        return std::unexpected(std::string("清单 JSON 解析失败: ") + E.what());
    }
    return parseManifestAdt(Adt);
}

} // namespace caelum::ui
