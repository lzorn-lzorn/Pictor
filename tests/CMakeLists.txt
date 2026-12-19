# Tests — 全部单元测试与性能基准合并为【单一】可执行目标 InfraTests。
#
# 刻意不使用 CTest 注册（避免为每个测试生成额外构建目标）；所有测试与基准
# 编译进同一个二进制，运行时通过子命令选择：
#
#   InfraTests           运行全部单元测试（等价于 `InfraTests test`）
#   InfraTests test ...  单元测试（--filter / --seed / --repeat / --list-tests / --out-dir）
#   InfraTests bench ... 性能基准（--filter / --min-time-ms / --iterations / --list / --out-dir）
#   InfraTests all       先跑单元测试，再跑性能基准
#
# 测试数据（config.ini）通过 TEST_DATA_DIR 定位；测试与基准报告默认写入
# TEST_OUTPUT_DIR（本目录在构建树中的对应位置），也可用 --out-dir 覆盖。
#
# 目录结构：
#   TestMain.cpp            统一入口（子命令分发）
#   TestFramework.h         轻量测试框架（断言、注册、控制台 + txt/XML 报告）
#   containers/             FlatHashTable / LinkedHashTable / IntrusiveRBTree 测试
#   functions/              infra::Optional 测试
#   math/                   数学库全套测试(标量/快速近似/半精度/向量/矩阵/四元数/
#                           几何/颜色/哈希 golden 冻结向量)
#   memory/                 AllocatorFacade 内存分配器测试
#   serde/                  Ini / SerdeEngine 测试（依赖 tests/config.ini）
#   string/                 StringSplit 测试（通用 Delimiter 切分族）
#   benchmark/              性能基准：哈希表 vs std::unordered_map，红黑树 vs std::set
#                           与数学库热点(Vec4/Mat4/四元数/颜色转换)

add_executable(InfraTests
    TestMain.cpp
    InfraUmbrellaTests.cpp
    asset/UrlTests.cpp
    asset/AssetTests.cpp
    containers/LinkedHashTableTests.cpp
    containers/IntrusiveRBTreeTests.cpp
    functions/HandlePoolTests.cpp
    functions/OptionalTests.cpp
    memory/SpanLifetimeTests.cpp
    memory/CacheCountTests.cpp
    memory/ScratchAllocatorTests.cpp
    serde/IniFileReaderTests.cpp
    serde/SerdeEngineTests.cpp
    string/StringSplitTests.cpp
    math/MathCommonTests.cpp
    math/VectorTests.cpp
    math/MatrixTests.cpp
    math/QuaternionTests.cpp
    math/GeometryTests.cpp
    math/ColorTests.cpp
    math/HashTests.cpp
    platform/PlatformEventQueueTests.cpp
    platform/PlatformWindowTests.cpp
    platform/PlatformMonitorTests.cpp
    platform/PlatformSurfaceTests.cpp
    platform/PlatformNullBackendTests.cpp
    platform/PlatformFontTests.cpp
    platform/PlatformFontTextTests.cpp
    platform/PlatformTimeTests.cpp
    benchmark/BenchmarkMain.cpp
    benchmark/HashTableBenchmark.cpp
    benchmark/RBTreeBenchmark.cpp
    benchmark/MemoryAllocatorBenchmark.cpp
    benchmark/MathBenchmark.cpp
)
# TODO(infra 迁移): 以下套件因 2026-12-12 infra 重构后的 API 漂移暂缓构建,
# 迁移到新 API 后恢复:
#   containers/FlatHashTableTests.cpp  — FlatHashTable::value_type 已私有化
#   event/EventBusTests.cpp            — EventBus::emitDeferred 签名变更
#   memory/MemoryAllocatorTests.cpp    — MemoryStatisticsObserver 等移入 infra::impl
#   memory/MemoryContractTests.cpp     — 同上(观察器/契约 API 漂移)
#   memory/MetadataBudgetTests.cpp     — ObserverAllocator 移入 infra::impl
#   memory/ReviewFindingsTests.cpp     — 同上
#   memory/SecurityHardeningTests.cpp  — 同上

# platform 测试链接 PlatformCore(平台无关前端 + Null/Mock 后端):
# 刻意不链接 GenericPlatform 聚合目标 —— 测试不依赖 SDL, headless CI 亦可用.
#
# 注意: infra 各模块为 OBJECT 库, 经 INTERFACE 伞形目标 Infra 传递时对象
# 文件不会进入最终链接行(见 ninja 的 order-only 依赖), 因此这里显式直连
# 各模块目标, 使其对象进入测试可执行文件(引擎侧的 Infra 动态库打包方案
# 落地后本段可收敛回 `Infra`).
target_link_libraries(InfraTests PRIVATE PlatformCore PlatformFont
    InfraCommon InfraMath InfraContainers InfraQueue InfraFunctions InfraAsset
    InfraMemory InfraTask InfraSerde InfraTracer InfraEvent InfraString)
target_include_directories(InfraTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(InfraTests PRIVATE cxx_std_23)

# AllocatorSweep — 独立 sweep 基准工具(AllocatorFacade vs malloc), 三维全面比较
# (分配频率/吞吐、分配尺寸、线程数), 输出 allocator_sweep.csv.
add_executable(AllocSweep
    benchmark/AllocatorSweep.cpp
)
# 同 InfraTests: OBJECT 库对象经 INTERFACE 伞形目标不进入链接行, 显式直连.
target_link_libraries(AllocSweep PRIVATE InfraMemory InfraCommon InfraMath InfraContainers)
target_include_directories(AllocSweep PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(AllocSweep PRIVATE cxx_std_23)
target_compile_definitions(InfraTests PRIVATE
    TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    PICTOR_TEST_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    PICTOR_TEST_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
)

if(MSVC)
    target_compile_options(InfraTests PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraTests PRIVATE -Wall -Wextra)
endif()
