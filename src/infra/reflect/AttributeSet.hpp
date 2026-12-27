#pragma once
// AttributeSet.hpp — 用户注解(结构化、按消费者前缀、可合并)。
//
// 属性是"自动化能用"与"自动化好用"的分界线: 反射的自动化必须留出用户
// 干预口(重命名/排除/只读/默认值/优先级/文档)。核心键不带前缀; 消费者
// 专属扩展键用 "serde::xxx" / "ui::xxx" 形式, 互不污染。
//
// 与 C++26 反射的契约(两层架构的"tag 通道"):
//   C++23 编译器对无法识别的属性一律忽略, 因此凡 C++26 反射能在声明上
//   记录的信息([[reflect::...]] 与标准属性), 在 C++23 的动态反射里必须
//   经本 AttributeSet **手动携带**(条目宏的可选 Attrs 参数就是这条通道)。
//   C++26 生产者落地时, 把声明属性翻译成相同的键写入同一 AttributeSet,
//   消费端(serde/Lua/WasmHostABI/编辑器)不感知差异 —— 手动通道与语言
//   内建反射在此汇合。

#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace infra {

/**
 * @brief 属性值(封闭集合: 空/布尔/整型/浮点/字符串)
 */
using AttributeValue = std::variant<std::monostate, bool, int64_t, double, std::string>;

/**
 * @brief 一条属性(键 + 值)
 */
struct Attribute {
    std::string Key;
    AttributeValue Value;
};

/**
 * @brief 生成属性列表(供注册宏展开; 空参 = 空列表)
 * @tparam Items 属性(可变, 均须为 Attribute)
 * @param Args 属性实参
 * @return 属性向量
 */
template <typename... Items>
    requires(std::same_as<std::decay_t<Items>, Attribute> && ...)
[[nodiscard]] inline std::vector<Attribute> makeAttrs(Items... Args) {
    return std::vector<Attribute>{std::move(Args)...};
}

// ---- 核心属性工厂(宏可用; 字符串值均为字面量拷贝) ----
[[nodiscard]] inline Attribute attrName(std::string_view Name) {
    return Attribute{"name", std::string{Name}};
}
[[nodiscard]] inline Attribute attrExclude() {
    return Attribute{"exclude", std::monostate{}};
}
[[nodiscard]] inline Attribute attrReadonly() {
    return Attribute{"readonly", std::monostate{}};
}
[[nodiscard]] inline Attribute attrProperty() {
    return Attribute{"property", std::monostate{}};
}
[[nodiscard]] inline Attribute attrPriority(int64_t Priority) {
    return Attribute{"priority", Priority};
}
[[nodiscard]] inline Attribute attrPolicy(std::string_view Policy) {
    return Attribute{"policy", std::string{Policy}};
}
[[nodiscard]] inline Attribute attrCtor(std::string_view Name) {
    return Attribute{"ctor", std::string{Name}};
}
[[nodiscard]] inline Attribute attrDoc(std::string_view Doc) {
    return Attribute{"doc", std::string{Doc}};
}

// ---- serde 消费者专属属性("serde::" 前缀扩展键) ----
// 属性由反射注册条目携带, 序列化层(SerdeReflect/SerdeBinaryEngine)读取:
//   * serde::schema_version — 类型级 schema 版本(int64, >= 0); 参与二进制
//     对象头与反序列化的"新于读者则拒绝"校验;
//   * serde::binary_block — 字段级标记: std::vector<T>(T 平凡可拷贝)按
//     "长度前缀 + 原始字节"整体序列化, 不逐元素装箱(顶点/索引/曲线块).

[[nodiscard]] inline Attribute attrSerdeSchemaVersion(int64_t Version) {
    return Attribute{"serde::schema_version", Version};
}

[[nodiscard]] inline Attribute attrSerdeBinaryBlock() {
    return Attribute{"serde::binary_block", std::monostate{}};
}

/**
 * @brief 属性列表(保持声明序; 重复键时最近声明者胜)
 */
class AttributeSet {
public:
    AttributeSet() = default;

    explicit AttributeSet(std::vector<Attribute> Entries) : Entries(std::move(Entries)) {
    }

    /**
     * @brief 追加一条属性
     * @param Entry 属性
     */
    void add(Attribute Entry) {
        Entries.push_back(std::move(Entry));
    }

    /**
     * @brief 按键取值(最近声明者胜; 类型不符视为无)
     * @tparam T 期望值类型(monostate/bool/int64_t/double/std::string)
     * @param Key 键
     * @return 命中且类型匹配时的值
     */
    template <typename T>
    [[nodiscard]] std::optional<T> get(std::string_view Key) const {
        for (auto It = Entries.rbegin(); It != Entries.rend(); ++It) {
            if (It->Key == Key) {
                if (const T *Value = std::get_if<T>(&It->Value)) {
                    return *Value;
                }
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    /**
     * @brief 是否含指定键
     * @param Key 键
     * @return 是否含
     */
    [[nodiscard]] bool has(std::string_view Key) const {
        for (auto It = Entries.rbegin(); It != Entries.rend(); ++It) {
            if (It->Key == Key) {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief 按前缀过滤(消费者专属扩展键)
     * @param KeyPrefix 前缀("serde::")
     * @return 命中的属性指针(声明序)
     */
    [[nodiscard]] std::vector<const Attribute *> all(std::string_view KeyPrefix) const {
        std::vector<const Attribute *> Out;
        for (const Attribute &Entry : Entries) {
            if (Entry.Key.starts_with(KeyPrefix)) {
                Out.push_back(&Entry);
            }
        }
        return Out;
    }

    /**
     * @brief 原始条目(声明序, 只读)
     * @return 属性向量
     */
    [[nodiscard]] const std::vector<Attribute> &entries() const noexcept {
        return Entries;
    }

    [[nodiscard]] size_t size() const noexcept {
        return Entries.size();
    }

private:
    std::vector<Attribute> Entries;
};

} // namespace infra
