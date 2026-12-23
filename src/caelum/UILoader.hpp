// UILoader.hpp — UI 加载器(B 方案 v2): 中间结果 → 控件树.
//
// 表驱动执行链(不识别任何具体字段):
//   ① "type" 查 UIWidgetRegistry → 工厂建控件(未命中: 告警 + 跳过节点, 降级不崩溃)
//   ② 其余键查该类型字段表: 命中 → Apply(校验 + setter); 未命中 → 告警(前向兼容)
//   ③ 结构键: "id" / "slot"(挂接后按父类型插槽表应用) / "children"(递归)
//   ④ 顺序: widget 字段 → 挂接 → slot 字段 → 递归(挂接前的锚点暂存机制已就位)
//   ⑤ 深度/节点数上限; 错误带完整路径(root.children[0].slot.anchors)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/UIFieldTable.hpp>

#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

struct UILoadOptions {
    size_t MaxDepth = 64;    // 树深上限(复用 MaxUIDepth 语义)
    size_t MaxNodes = 4096;  // 节点总数上限
};

struct UILoadResult {
    std::unique_ptr<Widget> Root;
    std::vector<std::string> Warnings;  // 未知键/未知类型/降级记录
    std::vector<std::string> Errors;    // 加载错误(丢弃节点: slot 类型不匹配等)
};

class PICTOR_CORE_API UILoader {
public:
    UILoader() = delete;

    // 中间结果(SerdeADT) → 控件树; 失败返回带路径的错误消息.
    static std::expected<UILoadResult, std::string> load(infra::SerdeADT const& Adt,
                                                         UILoadOptions const& Options = {});

    // 文件 → 文本 → 中间结果 → 控件树(经 SerdeJsonEngine, 加载冷路径).
    static std::expected<UILoadResult, std::string> loadFile(std::string_view Path,
                                                             UILoadOptions const& Options = {});
};

} // namespace caelum::ui
