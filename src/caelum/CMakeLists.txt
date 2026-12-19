# Caelum — 引擎无关的 UI 框架(保留模式控件树 + 布局 + 失效 + 绘制记录 + 路由).
#
# 独立性契约:
#   * 不依赖 infra / engine 任何目标, 仅依赖 C++23 标准库;
#   * 渲染由外部实现 IUIRenderer 注入(引擎侧后续接入);
#   * 输入由外部把平台事件翻译为 caelum::ui::Ui*Event 后注入 UiRoot;
#   * 文本子系统(FreeType/HarfBuzz)后续里程碑接入, 不破坏本契约.
#
# 目录约定(按语义划分, 不按文件类型):
#   * 对外文件(无论 .cpp/.hpp)直接放本目录, 经 <caelum/...> 前缀包含;
#   * 内部实现放 impl/。
# 公共头三禁: 对外头不引入第三方类型 / 不暴露实现字段 / 不 include impl。

add_library(Caelum STATIC
    impl/StringId.cpp
    impl/DrawList.cpp
    impl/PaintContext.cpp
    impl/WidgetGeometry.cpp
    impl/Layout.cpp
    impl/Slot.cpp
    impl/FlexibleLayout.cpp
    impl/Widget.cpp
    impl/Dispatcher.cpp
    impl/Root.cpp
    impl/CanvasPanel.cpp
    impl/FlexibleBox.cpp
    impl/Button.cpp
)

# 对外头以 <caelum/...> 前缀包含: 对外 include 根为本目录的上一级.
target_include_directories(Caelum PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(Caelum PUBLIC cxx_std_23)

add_library(caelum::Caelum ALIAS Caelum)

if(MSVC)
    target_compile_options(Caelum PRIVATE /W4 /utf-8)
else()
    target_compile_options(Caelum PRIVATE -Wall -Wextra)
endif()
