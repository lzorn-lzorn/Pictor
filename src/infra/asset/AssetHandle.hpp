#pragma once
// ============================================================================
// AssetHandle.hpp — 资产运行时句柄(infra/asset 模块)
// ============================================================================
//
// [定位]
//   注册表槽位句柄: 轻量可拷贝, 带世代计数。资产被 evict/destroy 后
//   句柄立即失效(isAlive() = false), 把"删了还在用"变成显式可查状态
//   而非悬垂访问。句柄是运行时引用资产的规范形态; 值访问经
//   AssetManager::asset(Handle) → std::optional<Asset>。
//
// [线程契约] 句柄本身不可变, 任意线程可比较/拷贝; 存活性查询与
//   池操作同线程(与 AssetManager 单所有者契约一致)。

#include <infra/functions/Handle.hpp>

#include <cstdint>

namespace infra::asset {

/** @brief 资产槽位标签(HandlePool 世代域)。 */
struct AssetSlotTag {};

/** @brief 运行时资产句柄(与 AssetManager 的槽位池配对)。 */
using AssetHandle = infra::Handle<AssetSlotTag>;

} // namespace infra::asset
