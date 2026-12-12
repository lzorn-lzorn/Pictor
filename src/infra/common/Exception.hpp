#ifndef PICTOR_EXCEPTION_HPP
#define PICTOR_EXCEPTION_HPP

#include <exception>
#include <format>
#include <iterator>
#include <memory>
#include <new>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#  define HAS_EXCEPTIONS 1
inline constexpr bool GHasExceptionsFeature = true;
#else
#  define HAS_EXCEPTIONS 0
inline constexpr bool GHasExceptionsFeature = false;
#endif

// ---------------------------------------------------------------------------
// 无异常构建(-fno-exceptions / /EHs-c-)下的 try/catch 兼容宏:
//   有异常时等价于 try / catch(const std::exception &) / catch(...) / throw;
//   无异常时 try 体照常执行(if (true)), catch 体成为死代码(if (false) 且仍参与
//   编译, 因此 catch 体内对异常变量的引用依然合法), rethrow 退化为 terminate。
// 与 nlohmann::json / toml++ 两处 vendor 库的做法一致, 供 infra 自身使用。
// ---------------------------------------------------------------------------
#if HAS_EXCEPTIONS
#  define PICTOR_TRY try
#  define PICTOR_CATCH(EVar) catch (const std::exception &EVar)
#  define PICTOR_CATCH_ALL catch (...)
#  define PICTOR_RETHROW throw
#else
#  define PICTOR_TRY if (true)
#  define PICTOR_CATCH(EVar) if (std::exception EVar; false)
#  define PICTOR_CATCH_ALL if (false)
#  define PICTOR_RETHROW std::terminate()
#endif

namespace infra::impl {

template <typename Exception, typename... Args>
[[noreturn]] inline void throwFormatted(
        std::source_location Loc,
        std::format_string<Args...> Fmt, Args &&...FmtArgs) {
#if HAS_EXCEPTIONS
    std::string Msg = std::format(Fmt, std::forward<Args>(FmtArgs)...);
    (void)std::format_to(std::back_inserter(Msg), " [{}:{}]",
                         Loc.file_name(), Loc.line());
    throw Exception(std::move(Msg));
#else
    (void)Loc; (void)Fmt; ((void)FmtArgs, ...);
    std::terminate();
#endif
}

} // namespace infra::impl


// ---------------------------------------------------------------------------
// 失败返回 nullptr 的分配(两种构建模式下都不抛出):
//   有异常时经 traits 分配并捕获一切失败; 无异常时优先使用分配器自带的
//   nothrow 重载(std::allocator 恒提供), 否则退回普通分配(失败由运行库终止)。
// ---------------------------------------------------------------------------
template <typename AllocatorT>
[[nodiscard]] inline typename std::allocator_traits<AllocatorT>::pointer
tryAllocate(AllocatorT &Alloc, typename std::allocator_traits<AllocatorT>::size_type Count) noexcept {
    using Traits = std::allocator_traits<AllocatorT>;
#if HAS_EXCEPTIONS
    PICTOR_TRY {
        return Traits::allocate(Alloc, Count);
    }
    PICTOR_CATCH_ALL {
        return nullptr;
    }
#else
    if constexpr (requires { Alloc.allocate(Count, std::nothrow); }) {
        return Alloc.allocate(Count, std::nothrow);
    }
    else {
        return Traits::allocate(Alloc, Count); // 无异常构建: 分配失败由分配器/运行库终止
    }
#endif
}

// ---------------------------------------------------------------------------
// throwXXX 族: 语义上不可恢复的错误统一经此抛出/终止。
//   有异常时抛出对应标准异常(带 source_location 与格式化消息);
//   无异常时 std::terminate() —— 关闭异常同样保证安全, 绝不静默破坏不变量。
// ---------------------------------------------------------------------------
[[noreturn]] inline void throwOverFlowException(const char *Msg = "std::overflow_error", std::source_location Loc = std::source_location::current()) {
    infra::impl::throwFormatted<std::overflow_error>(Loc, "{}", Msg);
}
[[noreturn]] inline void throwOutOfRangeException(const char *Msg = "std::out_of_range", std::source_location Loc = std::source_location::current()) {
    infra::impl::throwFormatted<std::out_of_range>(Loc, "{}", Msg);
}
[[noreturn]] inline void throwInvalidArgumentException(const char *Msg = "std::invalid_argument", std::source_location Loc = std::source_location::current()) {
    infra::impl::throwFormatted<std::invalid_argument>(Loc, "{}", Msg);
}
[[noreturn]] inline void throwLengthErrorException(const char *Msg = "std::length_error", std::source_location Loc = std::source_location::current()) {
    infra::impl::throwFormatted<std::length_error>(Loc, "{}", Msg);
}
[[noreturn]] inline void throwLogicErrorException(const char *Msg = "std::logic_error", std::source_location Loc = std::source_location::current()) {
    infra::impl::throwFormatted<std::logic_error>(Loc, "{}", Msg);
}
[[noreturn]] inline void throwRuntimeErrorException(const char *Msg = "std::runtime_error", std::source_location Loc = std::source_location::current()) {
    infra::impl::throwFormatted<std::runtime_error>(Loc, "{}", Msg);
}

// ---- modern：format_string，编译期校验 ----
// @notice 格式化重载把 source_location 放在【首位】且带默认实参: 默认实参在
//         调用点求值, 诊断位置即调用方(而非本包装文件)。format_string 参数包
//         位于末尾, 规避 MSVC 对"参数包后跟默认参数"的推导缺陷(包被推导为空、
//         末参被误当作 source_location, 表现为 C2660/C2665)。
template <typename... Args>
[[noreturn]] inline void throwOverFlowException(
        std::source_location Loc, std::format_string<Args...> Fmt, Args &&...FmtArgs) {
    infra::impl::throwFormatted<std::overflow_error>(Loc, Fmt, std::forward<Args>(FmtArgs)...);
}
template <typename... Args>
[[noreturn]] inline void throwOutOfRangeException(
        std::source_location Loc, std::format_string<Args...> Fmt, Args &&...FmtArgs) {
    infra::impl::throwFormatted<std::out_of_range>(Loc, Fmt, std::forward<Args>(FmtArgs)...);
}
template <typename... Args>
[[noreturn]] inline void throwInvalidArgumentException(
        std::source_location Loc, std::format_string<Args...> Fmt, Args &&...FmtArgs) {
    infra::impl::throwFormatted<std::invalid_argument>(Loc, Fmt, std::forward<Args>(FmtArgs)...);
}
template <typename... Args>
[[noreturn]] inline void throwLengthErrorException(
        std::source_location Loc, std::format_string<Args...> Fmt, Args &&...FmtArgs) {
    infra::impl::throwFormatted<std::length_error>(Loc, Fmt, std::forward<Args>(FmtArgs)...);
}
template <typename... Args>
[[noreturn]] inline void throwLogicErrorException(
        std::source_location Loc, std::format_string<Args...> Fmt, Args &&...FmtArgs) {
    infra::impl::throwFormatted<std::logic_error>(Loc, Fmt, std::forward<Args>(FmtArgs)...);
}
template <typename... Args>
[[noreturn]] inline void throwRuntimeErrorException(
        std::source_location Loc, std::format_string<Args...> Fmt, Args &&...FmtArgs) {
    infra::impl::throwFormatted<std::runtime_error>(Loc, Fmt, std::forward<Args>(FmtArgs)...);
}

[[noreturn]] inline void throwBadCastException() {
#if HAS_EXCEPTIONS
    throw std::bad_cast();
#else
    std::terminate();
#endif
}
[[noreturn]] inline void throwBadVariantAccessException() {
#if HAS_EXCEPTIONS
    throw std::bad_variant_access();
#else
    std::terminate();
#endif
}

[[noreturn]] inline void throwBadAllocException() {
#if HAS_EXCEPTIONS
    throw std::bad_alloc();
#else
    std::terminate();
#endif
}

#endif // PICTOR_EXCEPTION_HPP
