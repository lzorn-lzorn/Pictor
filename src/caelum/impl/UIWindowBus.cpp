// UIWindowBus.cpp — 窗口总线实现(补充方案 §3.3).

#include <caelum/UIWindowBus.hpp>

#include <caelum/UIWindow.hpp>

namespace caelum::ui {

DelegateHandle UIWindowBus::subscribe(std::string_view Topic,
                                      Delegate<void(UIBusMessage const&)> Handler)
{
    auto& DelegateSlot = Topics[std::string(Topic)];
    return DelegateSlot.subscribe(
        [Handler = std::move(Handler)](UIBusMessage const& Message) mutable {
            Handler(Message);
        });
}

void UIWindowBus::unsubscribe(std::string_view Topic, DelegateHandle Handle) noexcept
{
    auto It = Topics.find(std::string(Topic));
    if (It == Topics.end())
    {
        return;
    }
    It->second.unsubscribe(Handle);
    if (It->second.isEmpty())
    {
        Topics.erase(It);
    }
}

void UIWindowBus::publish(std::string_view Topic, std::string Payload, UIWindow* Sender)
{
    auto It = Topics.find(std::string(Topic));
    if (It == Topics.end())
    {
        return;
    }
    It->second(UIBusMessage{std::string(Topic), std::move(Payload), Sender});
}

void UIWindowBus::deliverTo(std::vector<UIWindow*> const& Windows,
                            UIBusMessage const& Message)
{
    for (UIWindow* Window : Windows)
    {
        if (Window)
        {
            Window->OnMessage(Message);
        }
    }
}

size_t UIWindowBus::subscriberCount(std::string_view Topic) const noexcept
{
    auto It = Topics.find(std::string(Topic));
    return It != Topics.end() ? It->second.size() : 0;
}

} // namespace caelum::ui
