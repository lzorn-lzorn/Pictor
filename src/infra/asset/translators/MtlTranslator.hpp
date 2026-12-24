#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// MtlTranslator.hpp — Wavefront MTL 材质库文本格式翻译器(infra/asset 模块)
// ============================================================================
//
// [职责]
//   把 MTL 文本翻译为格式无关中间表示: Asset(MaterialLibrary), 负载 =
//   PMT1 MtlData 二进制。贴图引用只保留相对路径文本('\' 归一为 '/'),
//   同时登记为资产依赖表(Canonical Url, 相对 MTL 所在目录解析; 未给出
//   mtllib 名称的 MTL 依赖按源目录解析)。
//
// [v1 语法子集]
//   newmtl name / Ka Kd Ks Ke(3 分量)/ Ns Ni d Tr(1 分量)/ illum(整数)
//   map_Ka map_Kd map_d map_Ks map_Ns map_bump bump(路径文本)
//   Tf(透射滤镜)只记诊断不存储; 行首 # 与空行忽略; 未知关键字静默跳过
//   (OBJ 导出器扩展面保持宽容); 重复 newmtl 同名 = 合并进同一材质
//   (后出现者覆盖数值)。
//
// [确定性] 遍历顺序 = 文件顺序; 无随机/无墙钟; 同输入必同输出(字节级)。

#include <infra/asset/translators/ITranslator.hpp>

namespace infra::asset {

class PICTOR_CORE_API MtlTranslator final : public ITranslator {
public:
    [[nodiscard]] std::string_view translatorId() const noexcept override
    {
        return "mtl.builtin";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::url::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override;

    std::expected<Asset, ImportError>
    translate(infra::url::Url Source, std::span<std::byte const> Bytes,
              TranslateContext const& Context) override;
};

} // namespace infra::asset
