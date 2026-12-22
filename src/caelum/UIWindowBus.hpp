// UIWindowBus.hpp — 窗口总线(补充方案 §3.3).
//
// 窗口间不持指针: publish(topic) 广播到订阅者; send(target) 定向投递到
// 窗口的 UIWindow::OnMessage(target = key/group/tag/broadcast)。内置
// topic(window.opened / window.closed / window.focused / route.changed /
// audio.focus.changed / layout.restored)由 UIApplication 发布。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/UIBusMessage.hpp>

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace caelum::ui {

class PICTOR_CORE_API UIWindowBus
{
public:
    UIWindowBus() = default;

    UIWindowBus(UIWindowBus const&) = delete;
    UIWindowBus& operator=(UIWindowBus const&) = delete;

    // 订阅 topic; 返回句柄可退订.
    DelegateHandle subscribe(std::string_view Topic,
                             Delegate<void(UIBusMessage const&)> Handler);
    void unsubscribe(std::string_view Topic, DelegateHandle Handle) noexcept;

    // 广播到订阅者(无订阅者 = 无副作用).
    void publish(std::string_view Topic, std::string Payload, UIWindow* Sender = nullptr);

    // 定向投递(目标匹配由调用方提供窗口列表 —— UIApplication 按
    // key/group/tag 收集后调用).
    static void deliverTo(std::vector<UIWindow*> const& Windows, UIBusMessage const& Message);

    [[nodiscard]] size_t topicCount() const noexcept { return Topics.size(); }
    [[nodiscard]] size_t subscriberCount(std::string_view Topic) const noexcept;

private:
    std::unordered_map<std::string, Delegate<void(UIBusMessage const&)>> Topics;
};

} // namespace caelum::ui
