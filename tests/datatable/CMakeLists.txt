# DataTableTests — infra/asset/datatable 契约测试(自包含断言骨架, 无第三方框架).
#
# 覆盖: TableData/TableWorkbook 序列化往返与不变量 / 主键哈希索引(构建、
# 查行、重复键与空键拒绝、索引序列化往返) / CSV 翻译(RFC4180 引号内逗号
# 与换行、空单元格、逐列类型推断、行宽不齐拒绝) / XLSX 程序化创建→翻译
# 往返 / DataTable 资产 codec 往返 / TableView 查询与错误定位。
# 链接 InfraDataTable + Infra 静态核心直接运行。
add_executable(DataTableTests
    TestMain.cpp
    DataTableTests.cpp
)
target_include_directories(DataTableTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_link_libraries(DataTableTests PRIVATE InfraDataTable Infra)
target_compile_features(DataTableTests PRIVATE cxx_std_23)

# XLSX 用例需要 OpenXLSX 头(InfraDataTable 对 OpenXLSX 是 PRIVATE 依赖,
# 不透传 include 目录); OpenXLSX 不可用(降级构建)时该用例经
# INFRA_DATATABLE_NO_OPENXLSX 编译剔除.
if(TARGET OpenXLSX)
    target_link_libraries(DataTableTests PRIVATE OpenXLSX)
    target_include_directories(DataTableTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../external/pugixml/src)
endif()

# 测试产物与引擎二进制同目录(便于复用工作目录约定).
set_target_properties(DataTableTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    target_compile_options(DataTableTests PRIVATE /W4 /utf-8 /Zc:preprocessor)
else()
    target_compile_options(DataTableTests PRIVATE -Wall -Wextra)
endif()

add_test(NAME DataTableTests COMMAND DataTableTests)
