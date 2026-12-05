// TypeName.hpp — 无 RTTI 的编译器内建类型名(事件注册表 / 调试显示用)。
//
// 事件系统整体禁用 RTTI(-fno-rtti 兼容):这里不用 typeid / dynamic_cast,
// 而是从编译器内建宏中提取类型名:
//   GCC/Clang : __PRETTY_FUNCTION__ 的 "T = ..." 段
//   MSVC      : __FUNCSIG__ 的 "typeName<...>" 段
// 名字只在事件类型首次注册时计算一次(冷路径),派发热路径只碰数字索引。

#ifndef PICTOR_EVENT_TYPE_NAME_HPP
#define PICTOR_EVENT_TYPE_NAME_HPP

#include <string_view>

namespace pictor::infra::detail {

// 返回 T 的规范类型名(含命名空间限定)。
template <class T>
[[nodiscard]] std::string_view typeName() noexcept {
#if defined(_MSC_VER)
    // __FUNCSIG__: "... typeName<struct EPlayerDied>(void)"
    const std::string_view Signature = __FUNCSIG__;
    constexpr std::string_view Prefix = "typeName<";
    const size_t Start = Signature.find(Prefix);
    if (Start == std::string_view::npos) {
        return Signature;
    }
    const size_t NameBegin = Start + Prefix.size();
    const size_t NameEnd = Signature.find(">(", NameBegin);
    if (NameEnd == std::string_view::npos) {
        return Signature.substr(NameBegin);
    }
    return Signature.substr(NameBegin, NameEnd - NameBegin);
#elif defined(__clang__) || defined(__GNUC__)
    // __PRETTY_FUNCTION__: "... typeName() [T = EPlayerDied; std::string_view = ...]"
    const std::string_view Signature = __PRETTY_FUNCTION__;
    constexpr std::string_view Marker = "T = ";
    const size_t Start = Signature.find(Marker);
    if (Start == std::string_view::npos) {
        return Signature;
    }
    const size_t NameBegin = Start + Marker.size();
    size_t NameEnd = Signature.find(';', NameBegin);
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

// 去除前导的 struct/class/enum 关键字与首尾空白,得到规范类型名。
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

} // namespace pictor::infra::detail

#endif // PICTOR_EVENT_TYPE_NAME_HPP
