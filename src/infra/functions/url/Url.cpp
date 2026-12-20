// ============================================================================
// Url.cpp — 全引擎通用资源定位器实现
// ============================================================================
//
// 解析/归一/规范文本全部在此; 语义见 Url.hpp 头注释。实现要点:
//   * scheme 提取时把 Windows 盘符(单字母 + ':' + '/'或'\')识别为文件路径;
//   * 文件路径的 '\\' 统一归一为 '/';
//   * host 归一小写(域名大小写不敏感), 路径大小写敏感不处理;
//   * 每个 Url 构造时一次性计算 Canonical + FNV-1a64, 之后全部 O(1)。

#include <infra/functions/url/Url.hpp>

#include <infra/math/Hash.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace infra::url {

namespace {

[[nodiscard]] constexpr bool isSchemeChar(char C) noexcept
{
    return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9')
        || C == '+' || C == '-' || C == '.';
}

[[nodiscard]] std::string lowercase(std::string_view Text)
{
    std::string Out(Text);
    for (char& C : Out) {
        if (C >= 'A' && C <= 'Z') {
            C = static_cast<char>(C - 'A' + 'a');
        }
    }
    return Out;
}

/** @brief 端口解析: 全数字且 ≤ 65535; 否则 0(视为未给出)。 */
[[nodiscard]] uint16_t parsePort(std::string_view Text) noexcept
{
    uint32_t Value = 0;
    for (char C : Text) {
        if (C < '0' || C > '9') {
            return 0;
        }
        Value = Value * 10 + static_cast<uint32_t>(C - '0');
        if (Value > 65535) {
            return 0;
        }
    }
    return static_cast<uint16_t>(Value);
}

/**
 * @brief 路径归一: 折叠重复 '/', 解析 '.'/'..'(绝对路径不越过根,
 *        相对路径保留无法消解的 ".."), 空段丢弃, 尾随 '/' 丢弃。
 */
[[nodiscard]] std::string normalizePath(std::string_view Raw)
{
    bool const Absolute = !Raw.empty() && Raw.front() == '/';
    std::vector<std::string_view> Parts;
    size_t Start = 0;
    while (Start <= Raw.size()) {
        size_t const End = Raw.find('/', Start);
        std::string_view const Part = Raw.substr(Start, End - Start);
        if (!Part.empty() && Part != ".") {
            if (Part == "..") {
                if (!Parts.empty() && Parts.back() != "..") {
                    Parts.pop_back();
                } else if (!Absolute) {
                    Parts.push_back(Part);   // 相对路径保留越根 ".."
                }
                // 绝对路径的越根 ".." 丢弃
            } else {
                Parts.push_back(Part);
            }
        }
        if (End == std::string_view::npos) {
            break;
        }
        Start = End + 1;
    }

    std::string Out;
    if (Absolute) {
        Out += '/';
    }
    for (size_t I = 0; I < Parts.size(); ++I) {
        if (I != 0) {
            Out += '/';
        }
        Out += Parts[I];
    }
    return Out;
}

/** @brief 文件路径归一: 反斜杠 → '/', 再走通用归一。 */
[[nodiscard]] std::string normalizeFilePath(std::string_view Raw)
{
    std::string Unified(Raw);
    for (char& C : Unified) {
        if (C == '\\') {
            C = '/';
        }
    }
    return normalizePath(Unified);
}

} // namespace

// ============================ 私有静态成员 ===============================

void infra::url::Url::finish(Url& Target) noexcept
{
    Target.HashValue = infra::hash::fnv1a64(
        reinterpret_cast<uint8_t const*>(Target.Canonical.data()),
        Target.Canonical.size());
}

void infra::url::Url::buildHttpCanonical(Url& Target) noexcept
{
    uint16_t const DefaultPort = (Target.SchemeValue == EUrlScheme::Http) ? 80 : 443;
    std::string Out = Target.SchemeText;
    Out += "://";
    Out += Target.Host;
    if (Target.Port != 0 && Target.Port != DefaultPort) {
        Out += ':';
        Out += std::to_string(Target.Port);
    }
    Out += Target.Path;
    if (!Target.Query.empty()) {
        Out += '?';
        Out += Target.Query;
    }
    if (!Target.Fragment.empty()) {
        Out += '#';
        Out += Target.Fragment;
    }
    Target.Canonical = std::move(Out);
}

// ============================ 构造 ==========================================

Url infra::url::Url::parse(std::string_view Text) noexcept
{
    if (Text.empty()) {
        return Url{};   // 空文本: 无效 Url
    }
    // ① scheme 提取: 首字符为字母、其余为 scheme 合法字符;
    //    单字母 scheme 后跟 '/' 或 '\\' 视为 Windows 盘符 → 文件路径。
    size_t const Colon = Text.find(':');
    std::string_view SchemeName;
    bool HasScheme = false;
    if (Colon != std::string_view::npos && Colon > 0) {
        char const First = Text[0];
        bool Valid = (First >= 'A' && First <= 'Z') || (First >= 'a' && First <= 'z');
        for (size_t I = 1; Valid && I < Colon; ++I) {
            Valid = isSchemeChar(Text[I]);
        }
        if (Valid) {
            bool const Drive = Colon == 1 && Colon + 1 < Text.size()
                && (Text[Colon + 1] == '/' || Text[Colon + 1] == '\\');
            HasScheme = !Drive;
            if (HasScheme) {
                SchemeName = Text.substr(0, Colon);
            }
        }
    }
    if (!HasScheme) {
        return fromFile(Text);
    }

    Url Result;
    Result.SchemeText = lowercase(SchemeName);
    std::string_view const Rest = Text.substr(Colon + 1);

    // ② 按 scheme 分类解析
    if (Result.SchemeText == "file") {
        std::string_view PathText = Rest;
        if (PathText.starts_with("//")) {
            PathText.remove_prefix(2);   // file:///path → /path; file://x → x
        }
        Result.SchemeValue = EUrlScheme::File;
        Result.Path = normalizeFilePath(PathText);
        Result.Canonical = "file://" + Result.Path;
    } else if (Result.SchemeText == "http" || Result.SchemeText == "https") {
        Result.SchemeValue = (Result.SchemeText == "http") ? EUrlScheme::Http : EUrlScheme::Https;
        std::string_view Remainder = Rest;
        std::string_view Authority;
        if (Remainder.starts_with("//")) {
            Remainder.remove_prefix(2);
            size_t const Slash = Remainder.find('/');
            Authority = Remainder.substr(0, Slash);
            Remainder = (Slash == std::string_view::npos)
                ? std::string_view{}
                : Remainder.substr(Slash);
        }
        size_t const HostEnd = Authority.find(':');
        Result.Host = lowercase(Authority.substr(0, HostEnd));
        if (HostEnd != std::string_view::npos) {
            Result.Port = parsePort(Authority.substr(HostEnd + 1));
        }
        if (Result.Host.empty()) {
            Result.SchemeValue = EUrlScheme::None;   // 无主机: 非法 http url
            Result.Canonical = std::string(Text);    // 原文保留便于诊断
            finish(Result);
            return Result;
        }

        size_t const QueryPos = Remainder.find('?');
        size_t const FragmentPos = Remainder.find('#');
        size_t const PathEnd = std::min(QueryPos, FragmentPos);
        Result.Path = normalizePath(Remainder.substr(0, PathEnd));
        if (!Result.Path.starts_with('/')) {
            Result.Path.insert(Result.Path.begin(), '/');
        }
        if (QueryPos != std::string_view::npos) {
            size_t const QueryEnd = (FragmentPos != std::string_view::npos && FragmentPos > QueryPos)
                ? FragmentPos
                : Remainder.size();
            Result.Query = std::string(Remainder.substr(QueryPos + 1, QueryEnd - QueryPos - 1));
        }
        if (FragmentPos != std::string_view::npos) {
            Result.Fragment = std::string(Remainder.substr(FragmentPos + 1));
        }
        buildHttpCanonical(Result);
    } else if (Result.SchemeText == "embedded") {
        std::string_view NameText = Rest;
        if (NameText.starts_with("//")) {
            NameText.remove_prefix(2);
        }
        Result.SchemeValue = EUrlScheme::Embedded;
        Result.Path = normalizePath(NameText);
        Result.Canonical = "embedded://" + Result.Path;
    } else {
        Result.SchemeValue = EUrlScheme::Unknown;
        Result.Path = std::string(Rest);
        Result.Canonical = Result.SchemeText + ":" + std::string(Rest);
    }

    finish(Result);
    return Result;
}

Url infra::url::Url::fromFile(std::string_view Path) noexcept
{
    Url Result;
    Result.SchemeValue = EUrlScheme::File;
    Result.SchemeText = "file";
    Result.Path = normalizeFilePath(Path);
    Result.Canonical = "file://" + Result.Path;
    finish(Result);
    return Result;
}

Url infra::url::Url::fromHttp(std::string_view Host, uint16_t Port,
                  std::string_view Path, bool Secure) noexcept
{
    Url Result;
    Result.SchemeValue = Secure ? EUrlScheme::Https : EUrlScheme::Http;
    Result.SchemeText = Secure ? "https" : "http";
    Result.Host = lowercase(Host);
    Result.Port = Port;
    Result.Path = normalizePath(Path);
    if (!Result.Path.starts_with('/')) {
        Result.Path.insert(Result.Path.begin(), '/');
    }
    buildHttpCanonical(Result);
    finish(Result);
    return Result;
}

Url infra::url::Url::fromEmbedded(std::string_view Name) noexcept
{
    Url Result;
    Result.SchemeValue = EUrlScheme::Embedded;
    Result.SchemeText = "embedded";
    Result.Path = normalizePath(Name);
    Result.Canonical = "embedded://" + Result.Path;
    finish(Result);
    return Result;
}

} // namespace infra::url
