//
// SerdeTomlEngine.hpp — TOML 后端
//
// SerdeADT <-> TOML 文本。TOML 无原生 binary / datetime / null 支持,
// 相应值在序列化时跳过, 读取时映射为字符串(日期时间)。
//

#ifndef INFRA_SERDE_TOML_ENGINE_HPP
#define INFRA_SERDE_TOML_ENGINE_HPP

#include <stdexcept>
#include <string>

#include <infra/serde/SerdeEngine.hpp>
#include <infra/common/Exception.hpp>

#include <sstream>
#include <infra/serde/detail/vendor/toml.hpp>

namespace pictor::infra{
// ========================= TOML 后端 =========================
class SerdeTomlEngine : public SerdeEngine {
public:
    SerdeADT parse(std::string_view Text) const override {
#if HAS_EXCEPTIONS
        // TOML_EXCEPTIONS=1 时 parse 直接返回 table，失败抛异常
        PICTOR_TRY {
            toml::table Tbl = toml::parse(getNormalizeText(Text)); // 同样先规整 \n \t / BOM / CRLF 再交给解析器
            return fromTomlTable(Tbl);
        }
        PICTOR_CATCH (E) {
            throwRuntimeErrorException("TOML parse error: {}", E.what());
        }
#else
        // 关闭异常时 toml++ 的 parse 返回 parse_result(失败不抛), 显式检查失败。
        toml::parse_result Res = toml::parse(getNormalizeText(Text));
        if (Res.failed()) [[unlikely]] {
            throwRuntimeErrorException("TOML parse error: {}", Res.error().description());
        }
        return fromTomlTable(Res.table());
#endif
    }

    std::string serialize(const SerdeADT &Adt) const override {
        if (!Adt.isObject())
            throwRuntimeErrorException("TOML root must be A table");
        toml::table Tbl = toTomlTable(Adt.asObject());
        std::ostringstream Oss;
        Oss << Tbl;

        std::string Text = Oss.str();
        if (Text.empty() || Text.back() != '\n') // 文件末尾统一补一个换行
            Text.push_back('\n');
        return Text;
    }

private:
    static void insertToml(toml::table &Tbl, const std::string &Key, const SerdeADT &V) {
        if (V.isString()) {
            Tbl.insert_or_assign(Key, V.asString());
        }
        else if (V.isInt()) {
            Tbl.insert_or_assign(Key, V.asInt());
        }
        else if (V.isUint()) {
            Tbl.insert_or_assign(Key, static_cast<std::int64_t>(V.asUint()));
        }
        else if (V.isDouble()) {
            Tbl.insert_or_assign(Key, V.asDouble());
        }
        else if (V.isBool()) {
            Tbl.insert_or_assign(Key, V.asBool());
        }
        else if (V.isArray()) {
            toml::array Arr;
            for (const auto &E: V.asArray()) {
                if (E.isObject()) {
                    toml::table Sub;
                    for (const auto &[K2, E2]: E.asObject())
                        insertToml(Sub, K2, E2);
                    Arr.push_back(std::move(Sub));
                }
                else if (E.isString()) {
                    Arr.push_back(E.asString());
                }
                else if (E.isInt()) {
                    Arr.push_back(E.asInt());
                }
                else if (E.isUint()) {
                    Arr.push_back(static_cast<std::int64_t>(E.asUint()));
                }
                else if (E.isDouble()) {
                    Arr.push_back(E.asDouble());
                }
                else if (E.isBool()) {
                    Arr.push_back(E.asBool());
                }
                // null / binary / datetime：TOML 无原生支持，跳过
            }
            Tbl.insert_or_assign(Key, std::move(Arr));
        }
        else if (V.isObject()) {
            toml::table Sub;
            for (const auto &[K2, E2]: V.asObject())
                insertToml(Sub, K2, E2);
            Tbl.insert_or_assign(Key, std::move(Sub));
        }
        // null / binary / datetime：跳过
    }

    static toml::table toTomlTable(const SerdeObject &Obj) {
        toml::table Tbl;
        for (const auto &[K, V]: Obj)
            insertToml(Tbl, K, V);
        return Tbl;
    }

    static SerdeADT fromTomlNode(const toml::node &node) {
        if (node.is_string())
            return SerdeADT{node.value<std::string>().value_or("")};
        if (node.is_integer())
            return SerdeADT{node.value<std::int64_t>().value_or(0)};
        if (node.is_floating_point())
            return SerdeADT{node.value<double>().value_or(0.0)};
        if (node.is_boolean())
            return SerdeADT{node.value<bool>().value_or(false)};
        if (node.is_array()) {
            SerdeArray Arr;
            for (const auto &E: *node.as_array())
                Arr.push_back(fromTomlNode(E));
            return SerdeADT{std::move(Arr)};
        }
        if (node.is_table()) {
            SerdeObject Obj;
            for (const auto &[K, V]: *node.as_table())
                Obj.emplace_back(K, fromTomlNode(V));
            return SerdeADT{std::move(Obj)};
        }
        if (node.is_date_time()) {
            std::ostringstream Oss;
            Oss << *node.as_date_time();
            return SerdeADT{Oss.str()};
        }
        return SerdeADT{nullptr};
    }

    static SerdeADT fromTomlTable(const toml::table &Tbl) {
        SerdeObject Obj;
        for (const auto &[K, V]: Tbl)
            Obj.emplace_back(K, fromTomlNode(V));
        return SerdeADT{std::move(Obj)};
    }
};
} // namespace pictor::infra

#endif // INFRA_SERDE_TOML_ENGINE_HPP
