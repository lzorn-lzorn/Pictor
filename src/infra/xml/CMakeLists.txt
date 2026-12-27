# InfraXml — XML DOM 模块: pugixml 之上的现代 C++20/23 封装.
#
#   * pugixml 为 PRIVATE 依赖: 公共头不暴露任何 pugixml 类型(内部实现
#     集中在 impl/XmlImpl.hpp, 仅模块 .cpp 包含);
#   * 公共 API 全部经 std::expected<T, XmlError> 报告可恢复错误; pugixml
#     保持上游默认(不启用 PUGIXML_NO_EXCEPTIONS), xpath 异常在 xpath()
#     边界内捕获转换;
#   * 节点/属性/范围为共享所有权的轻量视图: XmlDocument 析构后视图仍有效;
#   * InfraXml 不进入 Infra 伞形目标, 消费方(未来的 XML 导入器)直接链接
#     InfraXml(与 infra/asset 无耦合).

# ---- pugixml: 从 vendored 源文件静态编译(外部依赖, 全默认配置) ----
add_library(Pugixml STATIC ${CMAKE_SOURCE_DIR}/external/pugixml/src/pugixml.cpp)
target_include_directories(Pugixml PUBLIC ${CMAKE_SOURCE_DIR}/external/pugixml/src)

add_library(InfraXml STATIC
    XmlDocument.cpp
    XmlNode.cpp
    XmlAttribute.cpp
    XmlNodeRange.cpp
    XmlAttributeRange.cpp
    XmlXPathRange.cpp
)
add_library(infra::InfraXml ALIAS InfraXml)

# 暴露 src/ 作为 include 根, 使 <infra/xml/...> 前缀可用.
target_include_directories(InfraXml PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraXml PUBLIC cxx_std_23)

# 链接: Pugixml 严格 PRIVATE(类型不泄漏); InfraCommon 提供 Export.hpp 等公共头.
target_link_libraries(InfraXml PRIVATE Pugixml InfraCommon)

if(MSVC)
    target_compile_options(InfraXml PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraXml PRIVATE -Wall -Wextra)
endif()
