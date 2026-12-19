# Caelum — 引擎无关的 UI 框架(保留模式控件树 + 布局 + 失效 + 绘制记录 + 路由).
#
# 独立性契约:
#   * 不依赖 infra / engine 任何目标, 仅依赖 C++23 标准库;
#   * 渲染由外部实现 IUIRenderer 注入(引擎侧后续接入);
#   * 输入由外部把平台事件翻译为 caelum::ui::Ui*Event 后注入 UiRoot;
#   * 文本子系统(FreeType/HarfBuzz)后续里程碑在 src/text 接入, 不破坏本契约.
#
# 公共头三禁: 公共头不引入第三方类型 / 不暴露实现字段 / 不 include 实现头.

add_library(Caelum STATIC
    src/StringId.cpp
    src/ui/DrawList.cpp
    src/ui/PaintContext.cpp
    src/ui/WidgetGeometry.cpp
    src/ui/Layout.cpp
    src/ui/Slot.cpp
    src/ui/FlexibleLayout.cpp
    src/ui/Widget.cpp
    src/ui/Dispatcher.cpp
    src/ui/Root.cpp
    src/ui/widgets/CanvasPanel.cpp
    src/ui/widgets/FlexibleBox.cpp
    src/ui/widgets/Button.cpp
)

target_include_directories(Caelum PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/public)
target_compile_features(Caelum PUBLIC cxx_std_23)

add_library(caelum::Caelum ALIAS Caelum)

if(MSVC)
    target_compile_options(Caelum PRIVATE /W4 /utf-8)
else()
    target_compile_options(Caelum PRIVATE -Wall -Wextra)
endif()
