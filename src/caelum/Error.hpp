// Error.hpp — 错误通道: 参数校验异常 + 调试断言.
//
// 参考实现经 Error::raise(EErrorCode, msg) 抛错; 引擎无关版本直接收敛为
// 标准异常族 + 窄化断言宏, 语义一一对应:
//   InvalidArgument → throwInvalidArgument   Logic → throwLogicError
//   OutOfRange      → throwOutOfRange        Runtime → throwRuntimeError

#pragma once

#include <cassert>
#include <stdexcept>
#include <string>

namespace caelum {

[[noreturn]] inline void throwInvalidArgument(std::string_view Message)
{
    throw std::invalid_argument(std::string(Message));
}

[[noreturn]] inline void throwLogicError(std::string_view Message)
{
    throw std::logic_error(std::string(Message));
}

[[noreturn]] inline void throwOutOfRange(std::string_view Message)
{
    throw std::out_of_range(std::string(Message));
}

[[noreturn]] inline void throwRuntimeError(std::string_view Message)
{
    throw std::runtime_error(std::string(Message));
}

} // namespace caelum

// 调试断言(Debug 生效; Release 下约定为无操作, 与参考实现行为一致).
#define CAELUM_ASSERT(Condition, Message) assert((Condition) && (Message))
#define CAELUM_CHECK(Condition) assert(Condition)
