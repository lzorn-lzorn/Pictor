// UITemplateEngine.hpp — 列表/瓦片项模板引擎(规格 item-template).
//
// item_template 是模板引用: 注册的模板 id 或 .ui 片段路径. 模板内文本类
// 字段支持 "${field.path}" 占位符(纯字符串替换, 不做表达式求值; 未匹配
// 路径渲染为空串). 模板 ADT 解析一次缓存; 实例化 = 深拷贝 ADT + 替换 +
// 走 UILoader 同一条 buildNode 链(复用字段表/校验)。

#pragma once
#include <infra/common/Export.hpp>
#include <infra/serde/SerdeADT.hpp>

#include <caelum/widgets/Widget.hpp>

#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace caelum::ui {

class PICTOR_CORE_API UIItemTemplateRegistry
{
public:
    static UIItemTemplateRegistry& instance() noexcept;

    UIItemTemplateRegistry(UIItemTemplateRegistry const&) = delete;
    UIItemTemplateRegistry& operator=(UIItemTemplateRegistry const&) = delete;

    // 注册模板(模板 id 或 .ui 片段路径; 首次实例化时加载并缓存).
    void registerTemplate(std::string_view Id, std::string_view UiPath);
    void registerTemplate(std::string_view Id, infra::SerdeADT Fragment);

    /**
     * @brief 实例化模板: 深拷贝 + "${field.path}" 替换 + 建树.
     * @param Id 模板 id/路径
     * @param DataItem 数据项(对象; 取字段路径做文本替换)
     * @return 控件树根; 模板缺失/建树失败返回 nullptr
     */
    [[nodiscard]] std::unique_ptr<Widget> instantiate(std::string_view Id,
                                                      infra::SerdeADT const& DataItem);

    /**
     * @brief 把数据项重新绑定到已实例化的条目(回收池复用; 免重建).
     * @param Id 模板 id/路径(绑定路径清单按模板缓存)
     * @param ItemRoot 已实例化的条目根
     * @param DataItem 新数据项
     */
    void rebind(std::string_view Id, Widget& ItemRoot, infra::SerdeADT const& DataItem);

    [[nodiscard]] size_t templateCount() const noexcept { return Templates.size(); }

private:
    UIItemTemplateRegistry() = default;

    // 绑定路径(模板内 "${...}" 出现的控件树路径 → 数据字段路径).
    struct BindPath {
        std::vector<size_t> ChildPath;   // 从条目根起的 children 索引
        std::string Pattern;             // "${field.path}"
    };

    struct Entry {
        infra::SerdeADT Fragment;
        bool Loaded{false};
        std::string Path;
        std::vector<BindPath> Binds;     // 首实例化时编译
    };

    Entry& resolve(std::string_view Id);
    static void compileBinds(infra::SerdeADT const& Fragment, std::vector<BindPath>& Out);

    std::unordered_map<std::string, Entry> Templates;
};

// 便捷入口: 实例化模板(未注册时尝试按路径加载).
[[nodiscard]] PICTOR_CORE_API std::unique_ptr<Widget> instantiateItemTemplate(
    std::string_view Id, infra::SerdeADT const& DataItem);

} // namespace caelum::ui
