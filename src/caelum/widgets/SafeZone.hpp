// SafeZone.hpp — 安全区(规格 SafeZone): 平台安全区 + 显式 insets 单子容器.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class PICTOR_CORE_API SafeZone : public ContentWidget
{
public:
    SafeZone() = default;

    // 显式内边距(与平台安全区取并集; 桌面端平台区恒零).
    void setInsets(EdgeInsets Value);
    [[nodiscard]] EdgeInsets insets() const noexcept { return Insets; }

protected:
    void onArrange(Rect LocalContent) override;

private:
    EdgeInsets Insets{};
};

} // namespace caelum::ui
