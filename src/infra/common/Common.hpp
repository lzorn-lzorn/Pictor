#pragma once

#include <infra/common/Basic.hpp>
#include <infra/common/SIMDControlByte.hpp>
#include <infra/common/Basic.hpp>
#include <infra/common/Exception.hpp>
#include <infra/common/AtomicShared.hpp>
#include <infra/common/Export.hpp>

// ---- 标准库公共头集合 ----

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

template <class... Ts>
struct overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
overloaded(Ts...) -> overloaded<Ts...>;
