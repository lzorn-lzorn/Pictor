// UIBusMessage.hpp — 窗口总线消息与目标寻址(补充方案 §3.3).
//
// 目标寻址坐标即窗口在 json 里声明的 key/group/tags(§1.2); 订阅关系由
// 代码 API 建立, 总线负责按目标分发到窗口的 UIWindow::OnMessage。

#pragma once
#include <infra/common/Export.hpp>

#include <cstdint>
#include <string>

namespace caelum::ui {

class UIWindow;

// 定向目标: key / group / tag / broadcast.
struct UIBusTarget
{
    enum class EKind : uint8_t
    {
        Key,       // 窗口注册表键(所有实例)
        Group,     // schema.group
        Tag,       // schema.tags 任意命中
        Broadcast, // 全部窗口
    };

    EKind Kind{EKind::Broadcast};
    std::string Value;
};

// 总线消息(值语义; Sender 派发期有效).
struct UIBusMessage
{
    std::string Topic;
    std::string Payload;
    UIWindow* Sender{nullptr};
};

} // namespace caelum::ui
