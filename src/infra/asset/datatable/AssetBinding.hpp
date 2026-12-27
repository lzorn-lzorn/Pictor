#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// AssetBinding.hpp — infra::datatable 与 infra::asset 的显式集成点
// ============================================================================
//
// [解耦方向]
//   infra::asset 不感知数据表; 本文件把 DataTable 资产的全部能力以
//   "显式注册"注入资产系统(类别常量 EAssetType::DataTable 归本模块所有,
//   引擎引导或测试自行调用):
//     EAssetType::DataTable → 负载 = TableWorkbook 序列化二进制
//       解码产物 = infra::datatable::TableWorkbook(as<TableWorkbook>())
//   注册项: 1 个 codec + 2 个源翻译器(csv.datatable / xlsx.datatable)。
//   重复调用幂等(codec 注册表拒绝同类别二次注册; 翻译器注册表按 id 去重)。
//
// [编译开关] INFRA_DATATABLE_NO_OPENXLSX(OpenXLSX 不可用时的降级构建,
//   由本模块 CMake 注入): 跳过 XLSX 翻译器注册, CSV 路径与 codec 不受影响。

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/translators/ITranslator.hpp>

namespace infra::datatable {

/** @brief DataTable 资产类别常量(负载 = TableWorkbook 序列化二进制)。 */
inline constexpr infra::asset::EAssetType DataTableAssetType{
    infra::asset::EAssetType::DataTable};

/**
 * @brief 显式注册数据表资产集成(1 codec + CSV/XLSX 两个源翻译器)。
 * @note 重复调用幂等(注册表按类别/id 去重)。
 */
PICTOR_CORE_API void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                                              infra::asset::AssetCodecRegistry& Codecs);

} // namespace infra::datatable
