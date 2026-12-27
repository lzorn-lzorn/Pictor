# XmlTests — infra/xml 模块契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: 内存/文件解析与错误上下文 / 保存往返 / 节点·属性读取与严格类型
# 转换 / 范围迭代(children·attributes·xpath + views::filter)/ 共享所有权
# (文档析构后视图不悬垂)/ 程序化构建与序列化往返。pugixml 保持私有依赖,
# 测试只经 <infra/xml/...> 公共头访问。
add_executable(XmlTests
    TestMain.cpp
    XmlTests.cpp
)
target_include_directories(XmlTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
# InfraCommon 经 InfraXml 的 PRIVATE 链接传递(Export.hpp 等公共头由 src 根提供).
target_link_libraries(XmlTests PRIVATE InfraXml)
target_compile_features(XmlTests PRIVATE cxx_std_23)

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(XmlTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(XmlTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(XmlTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME XmlTests COMMAND XmlTests)
