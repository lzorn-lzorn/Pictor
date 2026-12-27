// ============================================================================
// AssetBinding.cpp — 数据表资产集成实现(codec + 翻译器注册)
// ============================================================================
//
// TableAssetCodec: 负载字节(TableWorkbook 序列化二进制)↔ TableWorkbook。
// 解码产物经 infra::Any 缓存, Asset::as<TableWorkbook>() 可取; 编码供
// Asset::fromNative / mutate 把运行期构造的工作簿写回资产字节。

#include <infra/asset/datatable/AssetBinding.hpp>

#include <infra/asset/datatable/CsvTableTranslator.hpp>
#include <infra/asset/datatable/TableWorkbook.hpp>
#ifndef INFRA_DATATABLE_NO_OPENXLSX
#    include <infra/asset/datatable/XlsxTableTranslator.hpp>
#endif

#include <infra/asset/Asset.hpp>
#include <infra/containers/Any.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace infra::datatable {

namespace {

/** @brief DataTable codec: 负载字节 ↔ TableWorkbook。 */
class TableAssetCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const& InAsset) override
    {
        std::expected<TableWorkbook, std::string> Workbook =
            TableWorkbook::deserialize(InAsset.bytes());
        if (!Workbook) {
            return std::unexpected("datatable decode: " + Workbook.error());
        }
        return infra::Any(std::in_place_type_t<TableWorkbook>(), std::move(*Workbook));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override
    {
        TableWorkbook const* Workbook = Native.castPtr<TableWorkbook>();
        if (!Workbook) {
            return std::unexpected("datatable encode: native object is not a TableWorkbook");
        }
        return serialize(*Workbook);
    }
};

} // namespace

void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                              infra::asset::AssetCodecRegistry& Codecs)
{
    // codec: 同类别重复注册被注册表拒绝 → 幂等。
    Codecs.registerCodec(DataTableAssetType, std::make_unique<TableAssetCodec>());
    // 源翻译器: 同 id 重复注册被拒绝 → 幂等; 注册顺序即认领顺序。
    Translators.add(std::make_unique<CsvTableTranslator>());
#ifndef INFRA_DATATABLE_NO_OPENXLSX
    Translators.add(std::make_unique<XlsxTableTranslator>());
#endif
}

} // namespace infra::datatable
