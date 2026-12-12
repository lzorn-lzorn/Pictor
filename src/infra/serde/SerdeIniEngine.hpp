//
// SerdeIniEngine.hpp — INI 后端
//
// SerdeADT(对象树) <-> Ini 文本的映射:
//   - 根对象的每个 object 成员 -> 一个 [Section]; 其标量/数组成员 -> Key = Value
//   - 根级标量/数组 -> 写入默认节, 读回时对称恢复为根级条目(不再包"节 -> 对象")
//   - 嵌套 object -> 点分键(parent.child = value), 读回时展开为嵌套对象
//   - 数组 -> 列表值 [a, b, c]; 列表元素要求为标量(数组嵌套对象不支持)
//   - 列表内字符串元素按明确编码约定: 写侧字符串一律引号包裹(内部 \ 与 " 转义),
//     读侧带引号 -> 字符串、无引号 -> 尝试数值推断 —— 数字字符串不再被静默推断
//     为数值; 无法推断的裸文本仍按原字符串读回
//   - null -> 空值; binary / datetime 不受 Ini 支持, 序列化时报错
//
// 注意: 引擎读写两侧使用宽容策略(任意 Section 名、键名不校验)。Ini 的解析与
//       查找语义(继承/插值/重复键等)在引擎路径上按默认策略生效; 需要更细粒度
//       控制时直接使用 Ini —— 配置文件仍是 Ini 独立用法的主流场景。
//       与默认节同名的真实 Section 会被当作根级条目展开(见 parse), 属编码约定。
//

#ifndef INFRA_SERDE_INI_ENGINE_HPP
#define INFRA_SERDE_INI_ENGINE_HPP
#pragma once

#include <expected>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <infra/serde/SerdeEngine.hpp>
#include <infra/serde/parser/Ini.hpp>
#include <infra/common/Exception.hpp>

namespace infra{
// ========================= INI 后端 =========================
class SerdeIniEngine : public SerdeEngine {
public:
    SerdeADT parse(std::string_view Text) const override {
        // 与 serialize 对称的宽容策略: 点分键(sub.key)与任意 Section 名均可读回
        IniPolicy Policy;
        Policy.AllowAnySectionName = true;
        Policy.KeyNameValidation   = false;
        Policy.ForbiddenKeyChars   = "";
        Ini Doc(Policy);

        std::expected<void, IniError> Parsed = Doc.parse(Text);
        if (!Parsed)
            throwRuntimeErrorException(std::source_location::current(), "INI parse error: {}", IniError::asString(Parsed.error()));

        SerdeObject Root;
        for (const std::string &Name: Doc.sections()) {
            const IniSection *Sec = Doc.section(Name);
            if (Sec == nullptr)
                continue;
            if (Name == Policy.DefaultSectionName) {
                // 写侧把根级标量/数组放进默认节; 读侧对称恢复为根级条目,
                // 不再包一层 "节 -> 对象", 根级标量可按原结构往返。
                for (const IniEntry &Entry: Sec->Entries)
                    insertDotted(Root, Entry.Key, variantToAdt(Entry.Value));
                continue;
            }
            SerdeObject Obj;
            for (const IniEntry &Entry: Sec->Entries)
                insertDotted(Obj, Entry.Key, variantToAdt(Entry.Value)); // 点分键(sub.key)展开回嵌套对象
            Root.emplace_back(Name, SerdeADT{std::move(Obj)});
        }
        return SerdeADT{std::move(Root)};
    }

    std::string serialize(const SerdeADT &Adt) const override {
        if (!Adt.isObject())
            throwRuntimeErrorException("INI serialize: root must be an object of sections");

        // 引擎写入用宽容策略: 任意非空 Section 名(写回时自动引号包裹),
        // 键名不做标识符校验(注意: 含特殊字符的键名无法被 Ini 解析回读)
        IniPolicy Policy;
        Policy.AllowAnySectionName = true;
        Policy.KeyNameValidation   = false;
        Policy.ForbiddenKeyChars   = "";
        Ini Doc(Policy);

        for (const auto &[SectionName, SectionValue]: Adt.asObject()) {
            if (!SectionValue.isObject()) {
                // 根级标量/数组 -> 放入默认 Section
                putEntry(Doc, std::string(Policy.DefaultSectionName), SectionName, SectionValue);
                continue;
            }
            for (const auto &[Key, Value]: SectionValue.asObject())
                putEntry(Doc, SectionName, Key, Value);
        }
        return Doc.serialize();
    }

private:
    /** @brief 把点分键 sub.key 展开为嵌套对象(覆盖已有值)。 */
    static void insertDotted(SerdeObject &Obj, std::string_view Key, SerdeADT Value) {
        const std::size_t Dot = Key.find('.');
        if (Dot == std::string_view::npos) {
            for (auto &[K, V]: Obj) {
                if (K == Key) {
                    V = std::move(Value);
                    return;
                }
            }
            Obj.emplace_back(std::string(Key), std::move(Value));
            return;
        }

        const std::string Head{Key.substr(0, Dot)};
        const std::string_view Tail = Key.substr(Dot + 1);
        for (auto &[K, V]: Obj) {
            if (K == Head) {
                if (!V.isObject())
                    V = SerdeADT{SerdeObject{}};
                insertDotted(V.asObject(), Tail, std::move(Value));
                return;
            }
        }
        SerdeObject Sub;
        insertDotted(Sub, Tail, std::move(Value));
        Obj.emplace_back(Head, SerdeADT{std::move(Sub)});
    }

    static SerdeADT variantToAdt(const IniVariant &V) {
        return std::visit(
            [](const auto &Value) -> SerdeADT {
                using T = std::decay_t<decltype(Value)>;
                if constexpr (std::is_same_v<T, IniStringList>) {
                    // 与写侧约定对称: 带引号的元素是字符串(去引号并反转义),
                    // 无引号元素尝试数值推断; 无法推断的裸文本按原字符串。
                    // 这样 "123" 这类数字字符串不会再被静默推断为数值。
                    SerdeArray Arr;
                    for (const std::string &Element: Value) {
                        if (Element.size() >= 2 && Element.front() == '"' && Element.back() == '"') {
                            Arr.emplace_back(unquoteListString(
                                std::string_view(Element).substr(1, Element.size() - 2)));
                            continue;
                        }
                        std::int64_t Int = 0;
                        if (impl::tryParseInt(Element, Int)) {
                            Arr.emplace_back(Int);
                            continue;
                        }
                        double Double = 0.0;
                        if (impl::tryParseDouble(Element, Double)) {
                            Arr.emplace_back(Double);
                            continue;
                        }
                        Arr.emplace_back(Element);
                    }
                    return SerdeADT{std::move(Arr)};
                } else {
                    return SerdeADT{Value};
                }
            },
            V);
    }

    static void putEntry(Ini &Doc,
                         const std::string &SectionName,
                         const std::string &Key,
                         const SerdeADT &Value) {
        if (Value.isObject()) {
            // 嵌套对象 -> 点分键
            for (const auto &[SubKey, SubValue]: Value.asObject())
                putEntry(Doc, SectionName, Key + "." + SubKey, SubValue);
            return;
        }

        std::expected<void, IniError> Result;
        if (Value.isNull())
            Result = Doc.set(SectionName, Key, "");
        else if (Value.isBool())
            Result = Doc.set(SectionName, Key, Value.asBool());
        else if (Value.isInt())
            Result = Doc.set(SectionName, Key, Value.asInt());
        else if (Value.isUint())
            Result = Doc.set(SectionName, Key, Value.asUint());
        else if (Value.isDouble())
            Result = Doc.set(SectionName, Key, Value.asDouble());
        else if (Value.isString())
            Result = Doc.set(SectionName, Key, Value.asString());
        else if (Value.isArray()) {
            std::vector<std::string> List;
            for (const SerdeADT &Element: Value.asArray()) {
                if (Element.isObject())
                    throwRuntimeErrorException("INI serialize: array of objects is not supported");
                List.push_back(adtToText(Element));
            }
            Result = Doc.set(SectionName, Key, List);
        }
        else {
            throwRuntimeErrorException("INI serialize: binary/datetime values are not supported by INI");
        }

        if (!Result)
            throwRuntimeErrorException(std::source_location::current(), "INI serialize: {}", IniError::asString(Result.error()));
    }

    static std::string adtToText(const SerdeADT &V) {
        if (V.isString())
            return quoteListString(V.asString());
        if (V.isBool())
            return V.asBool() ? "true" : "false";
        if (V.isInt())
            return std::to_string(V.asInt());
        if (V.isUint())
            return std::to_string(V.asUint());
        if (V.isDouble())
            return impl::doubleToString(V.asDouble());
        if (V.isNull())
            return "";
        throwRuntimeErrorException("INI serialize: unsupported array element");
    }

    // 列表内字符串元素的明确编码: 一律引号包裹(内部 \ 与 " 转义), 与读侧
    // "带引号 -> 字符串" 的约定配对; 数值/布尔保持裸文本。
    static std::string quoteListString(std::string_view S) {
        std::string Out;
        Out.reserve(S.size() + 2);
        Out.push_back('"');
        for (const char C: S) {
            if (C == '\\' || C == '"')
                Out.push_back('\\');
            Out.push_back(C);
        }
        Out.push_back('"');
        return Out;
    }

    // 去掉 quoteListString 加的引号并反转义(\\ 与 \"); 未知转义按原样保留。
    static std::string unquoteListString(std::string_view S) {
        std::string Out;
        Out.reserve(S.size());
        for (std::size_t I = 0; I < S.size(); ++I) {
            if (S[I] == '\\' && I + 1 < S.size() && (S[I + 1] == '\\' || S[I + 1] == '"')) {
                Out.push_back(S[++I]);
                continue;
            }
            Out.push_back(S[I]);
        }
        return Out;
    }
};
} // namespace infra

#endif // INFRA_SERDE_INI_ENGINE_HPP
