#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// PasTranslator.hpp — 引擎自导入翻译器(infra/asset 模块)
// ============================================================================
//
// [动机]
//   Asset 的中间表示(PAS1 二进制封装)本身可落盘为文件; 引擎需要能把这个
//   文件当作素材重新导入 —— 即"导入自己的状态"。PasTranslator 把 PAS1
//   封装直接解包为 Asset: 类型/字节/依赖/持久 Id 全部还原, 随后与其他
//   格式的产物一样进入管线、缓存与数据库。
//
// [识别] 魔数 'PAS1'(头 4 字节)或扩展名 .pas / .asset。
// [校验] Asset::unpack 的全量校验(魔数/版本/标志/HeaderCrc/依赖表/负载哈希)。

#include <infra/asset/translators/ITranslator.hpp>

namespace infra::asset {

class PICTOR_CORE_API PasTranslator final : public ITranslator {
public:
    [[nodiscard]] std::string_view translatorId() const noexcept override
    {
        return "pas.builtin";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::url::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override;

    std::expected<Asset, ImportError>
    translate(infra::url::Url Source, std::span<std::byte const> Bytes,
              TranslateContext const& Context) override;
};

} // namespace infra::asset
