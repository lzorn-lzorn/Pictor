//
// SerdeEngine.hpp — 序列化后端引擎(抽象基类 + 后端类型 + 共享文本工具)
//
// SerdeEngine 是“SerdeADT <-> 文本”的抽象后端，与反射、业务类型完全解耦。
// 具体格式各自一个文件:
//   - SerdeJsonEngine.hpp  (JSON 后端)
//   - SerdeTomlEngine.hpp  (TOML 后端)
//   - SerdeIniEngine.hpp   (INI 后端)
// 后端工厂见 SerdeEngineFactory.hpp; SerdeServer 通过 getEngineFor() 分派。
//

#ifndef INFRA_SERDE_ENGINE_HPP
#define INFRA_SERDE_ENGINE_HPP
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <expected>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <infra/common/Exception.hpp>
#include <infra/serde/SerdeADT.hpp>

namespace infra{
// ========================= 模式 / 后端类型 =========================
enum class ESerdeMode {
    Append,
    Overwrite
};

enum class ESerdeBackend {
    None,   // 初始化空状态
    Json,   // 将 SerdeADT 转化为 Json 文件
    Toml,   // 将 SerdeADT 转化为 Toml 文件
    Ini,    // 将 SerdeADT 转化为 Ini 文件
    Binary, // 直接将 SerdeADT 转化为二进制文件
};

inline std::string_view backendExtension(ESerdeBackend Backend) {
    switch (Backend) {
        case ESerdeBackend::Json:
            return "json";
        case ESerdeBackend::Toml:
            return "toml";
        case ESerdeBackend::Ini:
            return "ini";
        case ESerdeBackend::Binary:
            return "bin";
        default:
            return "";
    }
}

// ========================= 文本预处理（读取前先规整） =========================
// 序列化写出的是带 \n / \t 的文本；读取时先做一次规整，避免下列情况影响解析：
//   1) 文件带 UTF-8 BOM（Windows 编辑器常见）
//   2) CRLF / 单独的 CR（Windows 记事本换行）
//   3) 首尾多余空白（末尾换行、行尾空格）
inline bool isTextSpace(char C) noexcept {
    return C == ' ' || C == '\t' || C == '\n' || C == '\r' || C == '\f' || C == '\v';
}

inline std::string getNormalizeText(std::string_view Text) {
    constexpr std::string_view Bom = "\xEF\xBB\xBF"; // UTF-8 BOM
    if (Text.starts_with(Bom))
        Text.remove_prefix(Bom.size());

    std::string Out;
    Out.reserve(Text.size());
    for (const char C: Text)
        if (C != '\r') // CRLF / CR -> LF
            Out.push_back(C);

    // 首尾空白规整: 反向视图 + ranges 查找, 就地裁剪后返回
    const auto First = std::ranges::find_if_not(Out, isTextSpace);
    if (First == Out.end())
        return {};
    const auto Last = std::ranges::find_if_not(std::views::reverse(Out), isTextSpace).base();
    Out.erase(Last, Out.end());
    Out.erase(Out.begin(), First);
    return Out;
}

// ========================= 抽象后端 =========================
class SerdeEngine {
public:
    virtual ~SerdeEngine() = default;

    [[nodiscard]] virtual SerdeADT parse(std::string_view Text) const = 0;

    [[nodiscard]] virtual std::string serialize(const SerdeADT &Adt) const = 0;

    /**
     * @brief 字节级解析: 文本后端缺省实现 = "字节 → UTF-8 文本 → parse";
     *        二进制后端覆写为原生字节解码。
     * @param Bytes 输入字节(文本后端要求 UTF-8 编码)
     * @return 解析结果; 失败为诊断信息(异常归一为错误值)
     */
    [[nodiscard]] virtual std::expected<SerdeADT, std::string>
    parseBytes(std::span<std::byte const> Bytes) const
    {
        // 字节 → 文本(视作 char 序列; 编码合法性由具体文本后端校验)
        auto const *First = reinterpret_cast<char const *>(Bytes.data());
        std::string_view const Text{First, Bytes.size()};
        PICTOR_TRY { return parse(Text); }
        PICTOR_CATCH (E) { return std::unexpected(E.what()); }
    }

    /**
     * @brief 字节级序列化: 文本后端缺省实现 = "serialize → UTF-8 字节";
     *        二进制后端覆写为原生字节编码。
     * @param Adt 待序列化值
     * @return 序列化字节; 失败为诊断信息(异常归一为错误值)
     */
    [[nodiscard]] virtual std::expected<std::vector<std::byte>, std::string>
    serializeBytes(const SerdeADT &Adt) const
    {
        PICTOR_TRY {
            std::string const Text = serialize(Adt);
            std::vector<std::byte> Out(Text.size());
            std::memcpy(Out.data(), Text.data(), Text.size());
            return Out;
        }
        PICTOR_CATCH (E) { return std::unexpected(E.what()); }
    }
};
} // namespace infra

#endif // INFRA_SERDE_ENGINE_HPP
