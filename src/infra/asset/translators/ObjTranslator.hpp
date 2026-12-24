#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// ObjTranslator.hpp — Wavefront OBJ 文本格式翻译器(infra/asset 模块)
// ============================================================================
//
// [职责]
//   把 OBJ 文本翻译为格式无关中间表示:
//     * 单对象(无 o/g 或只有一个含面的组)  → Asset(Mesh), 负载 = PMS1 MeshData
//     * 多对象(多个含面的 o/g 组)          → Asset(Scene), 负载 = PSC1 SceneData
//   解析为流式按行处理, 全程遵守 ResourceLimits 与 stop_token 检查点;
//   可恢复问题(坏面/越界索引/退化三角形)记入诊断并跳过, 不中断整体导入。
//
// [v2 语法子集]
//   v x y z [w] / vn x y z / vt u v [w] / f i[/t][/n]...(负索引=相对当前数)
//   o name / g name(对象分组) / usemtl name(材质分组)
//   分组规则: 文件使用 usemtl 时材质分组优先 —— 同名材质跨组合并, 多材质
//   文件产出 SceneData(每对象名 = 材质名, 供消费方接同名材质库条目),
//   o/g 组名仅作诊断(3ds Max 等导出器常散布数百个无语义组名); 无 usemtl
//   的文件保持 v1 的 o/g 分组。
//   s 平滑组与 mtllib 只记诊断; 行首 # 与空行忽略。
//   法线策略: 面提供 vn 时用之; 未提供时按三角形平面法线(平坦着色)。
//
// [确定性] 遍历顺序 = 文件顺序; 无随机/无墙钟; 同输入必同输出(字节级)。

#include <infra/asset/translators/ITranslator.hpp>

namespace infra::asset {

class PICTOR_CORE_API ObjTranslator final : public ITranslator {
public:
    [[nodiscard]] std::string_view translatorId() const noexcept override
    {
        return "obj.builtin";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 2; }

    [[nodiscard]] bool handles(infra::url::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override;

    std::expected<Asset, ImportError>
    translate(infra::url::Url Source, std::span<std::byte const> Bytes,
              TranslateContext const& Context) override;
};

} // namespace infra::asset
