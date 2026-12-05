//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_FIXEDSTRING_HPP
#define PICTOR_INFRA_FIXEDSTRING_HPP

/**
 * @file FixedString.hpp
 * @brief 编译期定长字符串: 零堆分配、无分配器、平凡可复制, constexpr 友好。
 *
 * 与驻留字符串(InternedString)是两件不同的事, 不合并:
 * - FixedString 解决"已知上限的短标识符, 零堆分配";
 * - 驻留解决"全局唯一, 索引比较"。
 * 超长内容绝不静默截断: 编译期源 static_assert, 运行时源抛 std::length_error。
 * 与一切字符串类型的比较经隐式 StringView 退化统一(比较矩阵一次实现)。
 */

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include <infra/string/detail/StringView.hpp>
#include <infra/common/Exception.hpp>

namespace pictor::infra{
/**
 * @brief 编译期定长字符串
 * @tparam N 容量(单元数); 必须 > 0; N ≤ 255 时长度单字节存储(sizeof = N + 2)
 * @tparam CharType 字符类型 char / char16_t / char32_t
 */
template<std::size_t N, typename CharType = char>
class FixedString {
    static_assert(N > 0, "FixedString: N 必须大于 0");

public:
    using value_type       = CharType;
    using size_type        = std::size_t;
    using view_type        = BasicStringView<CharType>;
    using code_point_range = CodePointRange<CharType>;
    using const_iterator   = const CharType *;
    using LengthType       = std::conditional_t<(N < 256),
                                                 std::uint8_t,
                                                 std::conditional_t<(N < 65536), std::uint16_t, std::size_t>>;

    static constexpr size_type capacity() noexcept {
        return N;
    }

    /** @brief 空串 */
    constexpr FixedString() noexcept : Length(0) {
        Buffer[0] = CharType(0);
    }

    /**
     * @brief 从 NUL 结尾字符串构造
     * @param Str nullptr 视为空串; 超长抛 std::length_error
     */
    FixedString(const CharType *Str) : Length(0) {
        Buffer[0] = CharType(0);
        assign(Str);
    }

    /**
     * @brief 从字符串字面量构造(编译期检查容量)
     * @tparam M 字面量长度(含 NUL)
     * @param Literal 字符串字面量
     */
    template<std::size_t M>
    constexpr FixedString(const CharType (&Literal)[M]) : Length(0) {
        static_assert(M - 1 <= N, "FixedString: 字面量长度超过容量 N");
        Buffer[0] = CharType(0);
        assignView(view_type(Literal, M - 1));
    }

    /**
     * @brief 从视图构造
     * @param View 初始内容; 超长抛 std::length_error
     */
    FixedString(view_type View) : Length(0) {
        Buffer[0] = CharType(0);
        assignView(View);
    }

    /**
     * @brief 显式从运行时源构造
     * @param View 初始内容; 超长抛 std::length_error
     * @return 定长字符串
     */
    static FixedString makeFrom(view_type View) {
        return FixedString(View);
    }

    // ------------------------------------------------------------------ 修改
    /**
     * @brief 整体赋值(NUL 结尾源)
     * @param Str nullptr 视为空串; 超长抛 std::length_error
     */
    void assign(const CharType *Str) {
        assignView(Str ? view_type(Str) : view_type());
    }

    /**
     * @brief 整体赋值(视图源)
     * @param View 新内容; 超长抛 std::length_error(绝不静默截断)
     */
    void assign(view_type View) {
        assignView(View);
    }

    /**
     * @brief 追加内容
     * @param View 追加内容; 超长抛 std::length_error
     */
    void append(view_type View) {
        if (View.size() > N - Length) {
            throwLengthErrorException("FixedString::append: 内容超过容量 N");
        }
        std::char_traits<CharType>::copy(Buffer + Length, View.data(), View.size());
        Length          = static_cast<LengthType>(Length + View.size());
        Buffer[Length] = CharType(0);
    }

    /** @brief 追加单个单元; 已满时抛 std::length_error */
    void pushBack(CharType C) {
        append(view_type(&C, 1));
    }

    /** @brief 移除末单元; 空串为未定义行为 */
    void popBack() {
        --Length;
        Buffer[Length] = CharType(0);
    }

    /** @brief 清空 */
    void clear() noexcept {
        Length    = 0;
        Buffer[0] = CharType(0);
    }

    // ------------------------------------------------------------------ 访问
    [[nodiscard]] constexpr size_type size() const noexcept {
        return Length;
    }

    [[nodiscard]] constexpr bool isEmpty() const noexcept {
        return Length == 0;
    }

    [[nodiscard]] constexpr bool isFull() const noexcept {
        return Length == N;
    }

    [[nodiscard]] constexpr const CharType *data() const noexcept {
        return Buffer;
    }

    [[nodiscard]] constexpr const CharType *cStr() const noexcept {
        return Buffer;
    }

    constexpr const CharType *begin() const noexcept {
        return Buffer;
    }

    constexpr const CharType *end() const noexcept {
        return Buffer + Length;
    }

    constexpr const CharType &operator[](size_type Index) const noexcept {
        return Buffer[Index];
    }

    constexpr const CharType &front() const noexcept {
        return Buffer[0];
    }

    constexpr const CharType &back() const noexcept {
        return Buffer[Length - 1];
    }

    CharType &operator[](size_type Index) noexcept {
        return Buffer[Index];
    }

    CharType &front() noexcept {
        return Buffer[0];
    }

    CharType &back() noexcept {
        return Buffer[Length - 1];
    }

    /** @return 码点范围视图(迭代器分类见 CodePointIterator.hpp) */
    [[nodiscard]] code_point_range chars() const noexcept {
        return code_point_range(Buffer, Buffer + Length);
    }

    // ------------------------------------------------------------------ 视图/比较
    /** @brief 隐式退化为非拥有视图(比较矩阵的统一入口) */
    [[nodiscard]] constexpr operator view_type() const noexcept {
        return view_type(Buffer, Length);
    }

    [[nodiscard]] constexpr view_type view() const noexcept {
        return view_type(Buffer, Length);
    }

    // ------------------------------------------------------------------ 比较
    // 经视图退化统一(比较矩阵一次实现): UTF-8 字节序 == 码点序, 无需解码
    friend bool operator==(const FixedString &L, const FixedString &R) noexcept {
        return L.view() == R.view();
    }

    friend bool operator==(const FixedString &L, view_type R) noexcept {
        return L.view() == R;
    }

    friend bool operator==(view_type L, const FixedString &R) noexcept {
        return L == R.view();
    }

    friend bool operator==(const FixedString &L, const CharType *R) noexcept {
        return L.view() == view_type(R);
    }

    friend bool operator==(const CharType *L, const FixedString &R) noexcept {
        return view_type(L) == R.view();
    }

    friend bool operator!=(const FixedString &L, const FixedString &R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(const FixedString &L, view_type R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(view_type L, const FixedString &R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(const FixedString &L, const CharType *R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(const CharType *L, const FixedString &R) noexcept {
        return !(L == R);
    }

    friend bool operator<(const FixedString &L, const FixedString &R) noexcept {
        return L.view() < R.view();
    }

    friend bool operator<(const FixedString &L, view_type R) noexcept {
        return L.view() < R;
    }

    friend bool operator<(view_type L, const FixedString &R) noexcept {
        return L < R.view();
    }

    friend bool operator<(const FixedString &L, const CharType *R) noexcept {
        return L.view() < view_type(R);
    }

    friend bool operator<(const CharType *L, const FixedString &R) noexcept {
        return view_type(L) < R.view();
    }

    friend bool operator<=(const FixedString &L, const FixedString &R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(const FixedString &L, view_type R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(view_type L, const FixedString &R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(const FixedString &L, const CharType *R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(const CharType *L, const FixedString &R) noexcept {
        return !(R < L);
    }

    friend bool operator>(const FixedString &L, const FixedString &R) noexcept {
        return R < L;
    }

    friend bool operator>(const FixedString &L, view_type R) noexcept {
        return R < L;
    }

    friend bool operator>(view_type L, const FixedString &R) noexcept {
        return R < L;
    }

    friend bool operator>(const FixedString &L, const CharType *R) noexcept {
        return R < L;
    }

    friend bool operator>(const CharType *L, const FixedString &R) noexcept {
        return R < L;
    }

    friend bool operator>=(const FixedString &L, const FixedString &R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(const FixedString &L, view_type R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(view_type L, const FixedString &R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(const FixedString &L, const CharType *R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(const CharType *L, const FixedString &R) noexcept {
        return !(L < R);
    }

    /** @brief 交换内容(无分配, 数组级交换) */
    void swap(FixedString &Other) noexcept {
        const LengthType SelfLength  = Length;
        const LengthType OtherLength = Other.Length;
        CharType TmpBuffer[N + 1];
        std::char_traits<CharType>::copy(TmpBuffer, Buffer, SelfLength + 1);
        std::char_traits<CharType>::copy(Buffer, Other.Buffer, OtherLength + 1);
        std::char_traits<CharType>::copy(Other.Buffer, TmpBuffer, SelfLength + 1);
        Length       = OtherLength;
        Other.Length = SelfLength;
    }

private:
    // C++17 起 std::char_traits::copy 可常量求值, 直接走标准库拷贝
    constexpr void assignView(view_type View) {
        if (View.size() > N) {
            throwLengthErrorException("FixedString::assign: 内容超过容量 N");
        }
        std::char_traits<CharType>::copy(Buffer, View.data(), View.size());
        Length          = static_cast<LengthType>(View.size());
        Buffer[Length] = CharType(0);
    }

    CharType Buffer[N + 1];
    LengthType Length;
};

// CTAD: FixedString S{"hello"}; 自动推导 N
template<std::size_t M, typename CharType>
FixedString(const CharType (&)[M]) -> FixedString<M - 1, CharType>;

/**
 * @brief 从字面量构造定长字符串(N 自动推导)
 * @tparam M 字面量长度(含 NUL)
 * @param Literal 字符串字面量; 空字面量需要 N >= 1
 * @return FixedString<M-1, CharType>
 */
template<std::size_t M, typename CharType>
constexpr FixedString<M - 1, CharType> makeFixedString(const CharType (&Literal)[M]) {
    return FixedString<M - 1, CharType>(Literal);
}

/** @brief 自由交换函数 */
template<std::size_t N, typename CharType>
inline void swap(FixedString<N, CharType> &L, FixedString<N, CharType> &R) noexcept {
    L.swap(R);
}
} // namespace pictor::infra

#endif //PICTOR_INFRA_FIXEDSTRING_HPP
