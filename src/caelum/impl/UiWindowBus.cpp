// UiWindowBus.cpp — 窗口总线实现(补充方案 §3.3).

#include <caelum/UiWindowBus.hpp>

#include <caelum/UiWindow.hpp>

namespace caelum::ui {

DelegateHandle UiWindowBus::subscribe(std::string_view Topic,
                                      Delegate<void(UiBusMessage const&)> Handler)
{
    auto& DelegateSlot = Topics[std::string(Topic)];
    return DelegateSlot.subscribe(
        [Handler = std::move(Handler)](UiBusMessage const& Message) mutable {
            Handler(Message);
        });
}

void UiWindowBus::unsubscribe(std::string_view Topic, DelegateHandle Handle) noexcept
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

void UiWindowBus::publish(std::string_view Topic, std::string Payload, UiWindow* Sender)
{
    auto It = Topics.find(std::string(Topic));
    if (It == Topics.end())
    {
        return;
    }
    It->second(UiBusMessage{std::string(Topic), std::move(Payload), Sender});
}

void UiWindowBus::deliverTo(std::vector<UiWindow*> const& Windows,
                            UiBusMessage const& Message)
{
    for (UiWindow* Window : Windows)
    {
        if (Window)
        {
            Window->OnMessage(Message);
        }
    }
}

size_t UiWindowBus::subscriberCount(std::string_view Topic) const noexcept
{
    auto It = Topics.find(std::string(Topic));
    return It != Topics.end() ? It->second.size() : 0;
}

} // namespace caelum::ui
