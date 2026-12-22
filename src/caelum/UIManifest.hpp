// UIManifest.hpp — 工作区清单(补充方案 §4).
//
// 跨窗口信息集中在清单文件: 顶层 kind="manifest" 与窗口文件区分;
// 声明 workspace 根、启动窗口、窗口注册表、路由表、快捷键表、音频总线
// 树。没有清单时窗口仍可按路径直接打开, 路由/快捷键/总线走代码注册。

#pragma once
#include <infra/common/Export.hpp>
#include <infra/serde/SerdeADT.hpp>

#include <caelum/UIMediaRouter.hpp>
#include <caelum/UIRouter.hpp>
#include <caelum/UIShortcut.hpp>

#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

struct UIStartupWindowDesc
{
    std::string Window;                              // "window": 窗口 key 或文件路径
    std::map<std::string, std::string> Params;       // "params"
    bool Activate{true};                             // "activate"
};

struct UIWindowDecl
{
    std::string Key;                                 // "key"
    std::string File;                                 // "file"
    bool Singleton{false};                           // "singleton"
};

struct UIManifest
{
    std::string Workspace{"."};
    std::vector<UIStartupWindowDesc> StartupWindows;
    std::vector<UIWindowDecl> Windows;
    std::vector<UIRouteDesc> Routes;
    std::vector<UIShortcutDesc> Shortcuts;
    std::vector<UIAudioBusDesc> Buses;
    std::vector<std::string> Warnings;
};

// 解析清单文件; kind 非 "manifest" / JSON 语法错误 → 失败.
PICTOR_CORE_API std::expected<UIManifest, std::string> parseManifestFile(
    std::string_view Path);

// 从已解析的中间结果解析(测试/热重载用).
PICTOR_CORE_API std::expected<UIManifest, std::string> parseManifestAdt(
    infra::SerdeADT const& Adt);

} // namespace caelum::ui
