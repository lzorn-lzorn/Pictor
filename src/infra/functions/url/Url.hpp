#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// Url.hpp — 全引擎通用资源定位器(infra/functions/url 模块)
// ============================================================================
//
// [定位模型]
//   url = scheme "://" [host[:port]] path ["?" query] ["#" fragment]
//   无 scheme 前缀的文本一律按本地文件路径处理(File 分类)。
//
// [分类(文件要分类)]
//   File      本地文件: 绝对/相对路径; Windows 盘符("C:/"、"C:\\")与
//             反斜杠分隔统一归一为 '/'; '?'/'#' 视为文件名字符(不拆
//             query/fragment)。
//   Http/Https 网络资源(之后 rpc): 拆 host/port/query/fragment; host 归一小写;
//             默认端口(80/443)在规范文本中省略。
//   Embedded  编译期内嵌资源(逻辑名)。
//   Unknown   无法识别的 scheme 原文保留(自定义协议扩展, 如 ws://, grpc://)。
//
// [规范化(Canonical)]
//   路径统一 '/' 分隔: 折叠重复 '/', 解析 '.'/'..'(不越过根)。构造时一次性
//   计算 Canonical 规范文本与其 FNV-1a64 哈希 —— 相等/比较/容器键全部 O(1)
//   基于 Canonical。哈希不承诺跨版本稳定(见 infra/math/Hash.hpp 稳定性分档),
//   持久身份(序列化/跨会话)请用 infra::GId。
//
// [线程契约]
//   值语义, 构造后不可变, 任意线程可读。

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace infra::url {

enum class EUrlScheme : uint8_t {
    None,      // 空/无法解析
    File,      // file:// 或裸路径: 本地文件(绝对/相对/Windows 盘符)
    Http,      // http://  网络资源(之后 rpc)
    Https,     // https:// 网络资源(之后 rpc)
    Embedded,  // embedded:// 编译期内嵌资源(逻辑名)
    Unknown,   // 其他 scheme 原文保留(自定义协议扩展)
};

class PICTOR_CORE_API Url {
public:
    Url() = default;

    // ---- 构造 ----
    /** @brief 解析任意文本; 无 scheme 前缀按文件路径处理; 无法解析返回无效 Url。 */
    [[nodiscard]] static Url parse(std::string_view Text) noexcept;

    /** @brief 本地文件构造(绝对/相对/Windows 盘符)。 */
    [[nodiscard]] static Url fromFile(std::string_view Path) noexcept;

    /** @brief 网络资源构造(之后 rpc); 默认端口在规范文本中省略。 */
    [[nodiscard]] static Url fromHttp(std::string_view Host, uint16_t Port,
                                      std::string_view Path, bool Secure = false) noexcept;

    /** @brief 内嵌资源构造(编译期打进二进制的逻辑名)。 */
    [[nodiscard]] static Url fromEmbedded(std::string_view Name) noexcept;

    // ---- 分类 ----
    [[nodiscard]] EUrlScheme scheme() const noexcept { return SchemeValue; }
    [[nodiscard]] std::string_view schemeText() const noexcept { return SchemeText; }
    [[nodiscard]] bool isValid() const noexcept { return SchemeValue != EUrlScheme::None; }
    [[nodiscard]] bool isFile() const noexcept { return SchemeValue == EUrlScheme::File; }
    [[nodiscard]] bool isHttp() const noexcept
    {
        return SchemeValue == EUrlScheme::Http || SchemeValue == EUrlScheme::Https;
    }
    [[nodiscard]] bool isEmbedded() const noexcept { return SchemeValue == EUrlScheme::Embedded; }

    // ---- 组件 ----
    [[nodiscard]] std::string_view host() const noexcept { return Host; }
    [[nodiscard]] uint16_t port() const noexcept { return Port; }       // 未显式给出 = 0
    [[nodiscard]] std::string_view path() const noexcept { return Path; }   // 规范化路径
    [[nodiscard]] std::string_view query() const noexcept { return Query; } // 仅 http(s) 解析
    [[nodiscard]] std::string_view fragment() const noexcept { return Fragment; }

    // ---- 键语义 ----
    /** @brief 规范文本(比较/哈希/注册表键的权威形式)。 */
    [[nodiscard]] std::string_view toString() const noexcept { return Canonical; }
    /** @brief Canonical 的 FNV-1a64(运行时键; 不承诺跨版本稳定)。 */
    [[nodiscard]] uint64_t hash() const noexcept { return HashValue; }
    [[nodiscard]] explicit operator bool() const noexcept { return isValid(); }

    friend bool operator==(Url const& Left, Url const& Right) noexcept
    {
        return Left.Canonical == Right.Canonical;
    }
    friend bool operator<(Url const& Left, Url const& Right) noexcept
    {
        return Left.Canonical < Right.Canonical;
    }

private:
    /** @brief http(s) 规范文本(parse 与 fromHttp 共用; 实现于 Url.cpp)。 */
    static void buildHttpCanonical(Url& Target) noexcept;
    /** @brief 落定 Canonical 的 FNV-1a64(构造末段统一调用)。 */
    static void finish(Url& Target) noexcept;

    EUrlScheme  SchemeValue{EUrlScheme::None};
    std::string SchemeText;
    std::string Host;
    std::string Path;
    std::string Query;
    std::string Fragment;
    std::string Canonical;
    uint16_t    Port{0};
    uint64_t    HashValue{0};
};

} // namespace infra::url

namespace std {

/** @brief 使 Url 可直接用于 std::unordered_map/set 等标准容器。 */
template <>
struct hash<infra::url::Url>
{
    size_t operator()(infra::url::Url const& Value) const noexcept
    {
        return static_cast<size_t>(Value.hash());
    }
};

} // namespace std
