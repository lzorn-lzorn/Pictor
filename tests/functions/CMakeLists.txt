# functions — 测试(EXCLUDE_FROM_ALL, 开关 PICTOR_BUILD_TESTS=ON):
#   IntrusivePtrTests: 生命周期/引用计数/转换/比较/哈希/原子与非原子计数器/多线程冒烟.
#   FlagTests: infra::Flags 编译期约束/位运算/查询/遍历/修改/constexpr 求值.
# 可选 sanitizer 开关: -DINTRUSIVE_PTR_SANITIZE=address,undefined
#   (GCC/Clang: -fsanitize=address,undefined; MSVC: /fsanitize=address).
add_executable(IntrusivePtrTests EXCLUDE_FROM_ALL
    IntrusivePtrTests.cpp
    TestMain.cpp
)
target_include_directories(IntrusivePtrTests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_features(IntrusivePtrTests PRIVATE cxx_std_20)

if(MSVC)
    # /EHsc: 测试骨架以异常报告失败用例, 需要 C++ 展开语义.
    target_compile_options(IntrusivePtrTests PRIVATE /W4 /utf-8 /EHsc)
else()
    target_compile_options(IntrusivePtrTests PRIVATE -Wall -Wextra)
endif()

if(INTRUSIVE_PTR_SANITIZE)
    if(MSVC)
        target_compile_options(IntrusivePtrTests PRIVATE /fsanitize=${INTRUSIVE_PTR_SANITIZE})
        target_link_options(IntrusivePtrTests PRIVATE /fsanitize=${INTRUSIVE_PTR_SANITIZE})
    else()
        target_compile_options(IntrusivePtrTests PRIVATE
            -fsanitize=${INTRUSIVE_PTR_SANITIZE} -fno-omit-frame-pointer)
        target_link_options(IntrusivePtrTests PRIVATE -fsanitize=${INTRUSIVE_PTR_SANITIZE})
    endif()
endif()

add_test(NAME IntrusivePtrTests COMMAND IntrusivePtrTests)
set_tests_properties(IntrusivePtrTests PROPERTIES TIMEOUT 60)

# FlagTests: 纯头文件库测试(Flag.hpp 无链接依赖).
add_executable(FlagTests EXCLUDE_FROM_ALL
    FlagTests.cpp
    TestMain.cpp
)
target_include_directories(FlagTests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_features(FlagTests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(FlagTests PRIVATE /W4 /utf-8 /EHsc)
else()
    target_compile_options(FlagTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME FlagTests COMMAND FlagTests)
