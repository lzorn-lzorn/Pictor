#pragma once
// TypeName.hpp — 无 RTTI 的编译器内建类型名(反射身份键的提取处)。
//
// 反射系统整体不依赖 RTTI(-fno-rtti 兼容):这里不用 typeid / dynamic_cast,
// 而是从编译器内建宏中提取类型名:
//   GCC/Clang : __PRETTY_FUNCTION__ 的 "T = ..." 段
//   MSVC      : __FUNCSIG__ 的 "typeName<...>" 段
// 提取结果是编译期常量(constexpr), 供 TypeId 的限定名与哈希使用。
//
// 与 event/impl/TypeName.hpp 的差异: 本文件同时提供 constexpr 的
// qualifiedNameOf(限定名) 与短名/命名空间拆分, 且不依赖任何 infra 模块。

#include <string>
#include <string_view>
#include <vector>

namespace infra::impl {

// 返回 T 的编译器内建类型名(含命名空间限定, 可能带 struct/class/enum 前导)。
template <typename Ty>
[[nodiscard]] constexpr std::string_view typeName() noexcept {
#if defined(_MSC_VER)
    // __FUNCSIG__: "... typeName<struct testmath::Vec2>(void)"
    const std::string_view Signature = __FUNCSIG__;
    constexpr std::string_view Prefix = "typeName<";
    const size_t Start = Signature.find(Prefix);
    if (Start == std::string_view::npos) {
        return Signature;
    }
    const size_t NameBegin = Start + Prefix.size();
    const size_t NameEnd   = Signature.find(">(", NameBegin);
    if (NameEnd == std::string_view::npos) {
        return Signature.substr(NameBegin);
    }
    return Signature.substr(NameBegin, NameEnd - NameBegin);
#elif defined(__clang__) || defined(__GNUC__)
    // __PRETTY_FUNCTION__: Clang "… typeName() [Ty = testmath::Vec2]";
    // GCC "… typeName() [with Ty = testmath::Vec2; …]"(模板参数名即本函数的 Ty).
    const std::string_view Signature = __PRETTY_FUNCTION__;
    constexpr std::string_view Marker = "Ty = ";
    const size_t Start = Signature.find(Marker);
    if (Start == std::string_view::npos) {
        return Signature;
    }
    const size_t NameBegin = Start + Marker.size();
    size_t NameEnd         = Signature.find(';', NameBegin);
    if (NameEnd == std::string_view::npos) {
        NameEnd = Signature.find(']', NameBegin);
    }
    if (NameEnd == std::string_view::npos) {
        NameEnd = Signature.size();
    }
    return Signature.substr(NameBegin, NameEnd - NameBegin);
#else
    return "?";
#endif
}

// 去除前导的 struct/class/enum 关键字与首尾空白, 得到规范限定名。
[[nodiscard]] constexpr std::string_view stripTypeName(std::string_view Name) noexcept {
    for (const std::string_view Prefix : {"struct ", "class ", "enum "}) {
        if (Name.starts_with(Prefix)) {
            Name.remove_prefix(Prefix.size());
            break;
        }
    }
    while (!Name.empty() && Name.front() == ' ') {
        Name.remove_prefix(1);
    }
    while (!Name.empty() && Name.back() == ' ') {
        Name.remove_suffix(1);
    }
    return Name;
}

/**
 * @brief 编译期限定名(逻辑唯一键): "ns::Vec3"
 * @tparam Ty 目标类型
 * @return 指向编译期字符串常量的视图(内容稳定, 跨构建由编译器保证)
 */
template <typename Ty>
[[nodiscard]] constexpr std::string_view qualifiedNameOf() noexcept {
    return stripTypeName(typeName<Ty>());
}

/**
 * @brief 短名: 限定名最后一个 "::" 之后的部分("ns::Vec3" -> "Vec3")
 * @param QualifiedName 限定名
 * @return 拥有字符串(运行期构造)
 */
[[nodiscard]] inline std::string shortNameOf(std::string_view QualifiedName) {
    const size_t Pos = QualifiedName.rfind("::");
    return std::string(Pos == std::string_view::npos ? QualifiedName
                                                     : QualifiedName.substr(Pos + 2));
}

/**
 * @brief 命名空间列表: "ns::inner::Vec3" -> {"ns", "inner"}(运行期构造)
 * @param QualifiedName 限定名
 * @return 命名空间段(不含类型短名)
 */
[[nodiscard]] inline std::vector<std::string> namespaceListOf(std::string_view QualifiedName) {
    std::vector<std::string> Namespaces;
    size_t Begin = 0;
    while (true) {
        const size_t Pos = QualifiedName.find("::", Begin);
        if (Pos == std::string_view::npos) {
            break;
        }
        Namespaces.emplace_back(QualifiedName.substr(Begin, Pos - Begin));
        Begin = Pos + 2;
    }
    return Namespaces;
}

} // namespace infra::impl
