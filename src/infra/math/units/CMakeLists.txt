# InfraUnits — 单位系统(header-only, C++23, 无外部依赖).
#
# 维度/单位/Quantity/字面量(Units.hpp) + 世界存量常量(WorldUnits.hpp)
# + 物理引擎桥(PhysicsBridge.hpp)。消费方经 <infra/math/units/...> 包含。
#
# 挂载于 InfraMath(INTERFACE) 的 PUBLIC 链接: 经 Infra 伞形库传播到全部
# 构建形态(Engine.dll / 独立 Game.dll / 测试), 渲染器(mirfak)与资产导入器
# (infra/asset) 均可直接包含 —— 单位保证不依赖引擎是否构建。
add_library(InfraUnits INTERFACE
    Units.hpp
    WorldUnits.hpp
    PhysicsBridge.hpp
)
target_include_directories(InfraUnits INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_compile_features(InfraUnits INTERFACE cxx_std_23)