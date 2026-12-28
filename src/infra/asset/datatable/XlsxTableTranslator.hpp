#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// XlsxTableTranslator.hpp — XLSX → DataTable 资产翻译器(infra/asset/datatable)
// ============================================================================
//
// [职责]
//   OOXML 工作簿(.xlsx 字节) → Asset(EAssetType::DataTable), 负载 =
//   序列化 TableWorkbook(每工作表 → 一张 TableData, 表名 = 工作表名,
//   工作簿名 = 文件主干名)。解析经第三方 OpenXLSX(翻译器内部把源字节
//   落为临时文件走 path 入口, 用完即删)。
//
// [v1 规则]
//   首行 = 表头(单元格必须为非空字符串; 空名/重名 → TranslateFailed)。
//   列类型取自 XLValueType:
//     Integer→Int64, Float→Float64, Boolean→Bool, String→String,
//     Empty→Nullable(空值 Present 位 = 0), Error→TranslateFailed(带单元格引用)
//   列内混合: Integer+Float→Float64(整值转 double); Bool 与数值混合→String
//   (统一字符串化); 出现 String→String(其余单元格字符串化)。全空列→String。
//   主键列恒为列 0。
//
// [限额] 源 > Limits.MaxSourceBytes、行数 > MaxSceneObjects、列数 > 256
//   → LimitExceeded。Stop 令牌在入口与逐行检查 → Cancelled。
//   OpenXLSX 异常 → TranslateFailed。
//
// [确定性] 遍历序 = 工作表序/行列序; 字符串化数值用 std::to_chars
//   (最短路往返); 同输入必同输出(字节级)。

#include <infra/asset/translators/ITranslator.hpp>

namespace infra::datatable {

class PICTOR_CORE_API XlsxTableTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view getTranslatorId() const noexcept override
    {
        return "xlsx.datatable";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override;

    std::expected<infra::asset::Asset, infra::asset::ImportError>
    translate(infra::Url Source, std::span<std::byte const> Bytes,
              infra::asset::TranslateContext const& Context) override;
};

} // namespace infra::datatable
