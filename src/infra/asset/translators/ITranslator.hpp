#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// ITranslator.hpp — 格式翻译层: 唯一认识源格式的扩展点(infra/asset 模块)
// ============================================================================
//
// [职责边界]
//   源格式的全部知识(语法、单位、惯例、第三方解码库)必须封闭在 ITranslator
//   实现内; 翻译产物是格式无关的 Asset(负载为中间表示二进制或保留的源字节,
//   见各翻译器)。管线步骤、构建、缓存、数据库均不感知格式。
//
// [选择语义]
//   TranslatorRegistry 按注册顺序询问 handles(Url, 头字节): 第一个认领者
//   执行, 无认领者返回 NoTranslator。注册是显式的(实例注入), 本模块不提供
//   全局单例注册表 —— 引擎侧由 AssetModule 组装, 测试自行组装。
//
// [取消与诊断]
//   translate 通过 TranslateContext 获得 stop_token(协作检查点)与共享诊断
//   容器(可恢复告警; 每条带行号/节点定位)。致命失败走返回值 ImportError。

#include <infra/asset/Asset.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/functions/url/Url.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace infra::asset {

/** @brief 翻译上下文(只读引用; 由 ImportService 构造)。 */
struct TranslateContext {
    ImportSettings const& Settings;
    ResourceLimits const& Limits;
    std::stop_token Stop;
    std::vector<std::string>& Diagnostics;
};

/**
 * @brief 格式翻译器接口: 源字节 → 格式无关 Asset。
 * @note 翻译器必须: ① 入口自检输入大小; ② 全程遵守 Limits; ③ 定期检查
 *       Stop; ④ 实现为可重入(无静态可变状态, 多任务可并行翻译)。
 */
class PICTOR_CORE_API ITranslator {
public:
    virtual ~ITranslator() = default;

    /** @brief 翻译器身份(缓存键分量; 保持稳定, 如 "obj.builtin")。 */
    [[nodiscard]] virtual std::string_view translatorId() const noexcept = 0;

    /** @brief 语义版本(算法/输出变化必须递增; 缓存键分量)。 */
    [[nodiscard]] virtual uint32_t version() const noexcept = 0;

    /** @brief 是否认领该源(扩展名 + 头字节嗅探; HeadBytes 最多 64 字节)。 */
    [[nodiscard]] virtual bool handles(infra::url::Url const& Source,
                                       std::span<std::byte const> HeadBytes) const noexcept = 0;

    /** @brief 执行翻译; 失败返回 ImportError(Stage=Translate)。 */
    virtual std::expected<Asset, ImportError>
    translate(infra::url::Url Source, std::span<std::byte const> Bytes,
              TranslateContext const& Context) = 0;
};

/** @brief 翻译器注册表(实例注入; 注册顺序即询问顺序; 单所有者, 不可拷贝)。 */
class PICTOR_CORE_API TranslatorRegistry {
public:
    TranslatorRegistry() = default;
    TranslatorRegistry(TranslatorRegistry const&) = delete;
    TranslatorRegistry& operator=(TranslatorRegistry const&) = delete;
    TranslatorRegistry(TranslatorRegistry&&) = default;
    TranslatorRegistry& operator=(TranslatorRegistry&&) = default;

    /** @brief 显式注册(同 id 重复注册被拒绝, 返回 false)。 */
    bool add(std::unique_ptr<ITranslator> Translator);

    /** @brief 按注册顺序询问 handles, 返回第一个认领者; 无认领者返回 nullptr。 */
    [[nodiscard]] ITranslator* findFor(infra::url::Url const& Source,
                                       std::span<std::byte const> HeadBytes) const noexcept;

    [[nodiscard]] size_t size() const noexcept { return Translators.size(); }

private:
    std::vector<std::unique_ptr<ITranslator>> Translators;
};

} // namespace infra::asset
