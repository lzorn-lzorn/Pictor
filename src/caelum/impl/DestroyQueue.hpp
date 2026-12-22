// impl/DestroyQueue.hpp — 延迟销毁队列(评审 P0-1 修复).
//
// 机制: 控件经 DetachedWidget(自定义删除器)或 Slot 析构脱离树时, 若正处于
// 事件派发中, 对象移入本队列而非立即析构 —— 派发栈上的局部指针全程有效,
// "点击回调中销毁自身控件"由此安全; 事件处理完毕(或帧末/根析构)由 UIRoot
// 统一清空(析构实际发生).
#pragma once

#include <caelum/widgets/Widget.hpp>

#include <atomic>
#include <memory>
#include <vector>

namespace caelum::ui {

struct WidgetDestroyQueue
{
    std::atomic<uint32_t> DispatchingDepth{0};
    std::vector<std::unique_ptr<Widget>> Pending;

    [[nodiscard]] bool isDispatching() const noexcept
    {
        return DispatchingDepth.load(std::memory_order_relaxed) != 0;
    }
};

// WidgetDeleter::operator() 定义于 impl/Widget.cpp(声明见 Widget.hpp).

} // namespace caelum::ui
