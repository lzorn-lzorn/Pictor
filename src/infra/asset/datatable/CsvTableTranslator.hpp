#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// CsvTableTranslator.hpp — CSV → DataTable 资产翻译器(infra/asset/datatable)
// ============================================================================
//
// [职责]
//   RFC4180 CSV 文本(内存字节) → Asset(EAssetType::DataTable), 负载 =
//   序列化 TableWorkbook(单 Sheet, 表名 = 文件主干名)。解析经第三方
//   csv-parser(流式入口, 引号内逗号/换行/转义按 RFC4180)。
//
// [v1 规则]
//   首行 = 表头(列名; 空名/重名 → TranslateFailed)。逐列全行类型推断:
//     无空单元格且全部严格解析为 int64            → Int64
//     否则全部非空单元格严格解析为 double         → Float64
//     否则(含全空列 / 混合文本)                  → String
//   出现空单元格的列 Nullable = true(空值 Present 位 = 0)。
//   主键列恒为列 0。行宽与表头不一致 → TranslateFailed(带行号)。
//
// [限额] 源 > Limits.MaxSourceBytes、行数 > MaxSceneObjects、列数 > 256
//   → LimitExceeded。Stop 令牌在入口与逐行检查 → Cancelled。
//
// [确定性] 遍历序 = 文件序; 类型推断为纯函数; 同输入必同输出(字节级)。

#include <infra/asset/translators/ITranslator.hpp>

namespace infra::datatable {

class PICTOR_CORE_API CsvTableTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view getTranslatorId() const noexcept override
    {
        return "csv.datatable";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override;

    std::expected<infra::asset::Asset, infra::asset::ImportError>
    translate(infra::Url Source, std::span<std::byte const> Bytes,
              infra::asset::TranslateContext const& Context) override;
};

} // namespace infra::datatable
