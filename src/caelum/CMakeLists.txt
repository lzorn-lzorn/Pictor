# Caelum — UI 框架(保留模式控件树 + 布局 + 失效 + 绘制记录 + 路由).
#
# 依赖契约:
#   * 依赖 infra: 数学经 InfraMath(header-only); 字符串转码经 InfraString
#     (header-only); 字体低层(解析/整形/光栅化/排版)经 PlatformFont 的
#     FontTextBackend(FreeType/HarfBuzz, 平台头不出公共头);
#   * 渲染由外部实现 IUIRenderer 注入(引擎侧后续接入); 文本图集纹理经
#     同一接口上传;
#   * 输入由外部把平台事件翻译为 caelum::ui::UI*Event 后注入 UIRoot.
#
# 目录约定(按语义划分, 不按文件类型):
#   * 对外文件(无论 .cpp/.hpp)按语义划分: 控件实现放 widgets/, 布局放
#     layout/, 其余放本目录; 一律经 <caelum/...> 前缀包含;
#   * 根层内部实现放 impl/。
# 命名遵循 docs/devnote.md: 类型/成员大驼峰(成员无尾下划线)、函数小驼峰、
# I-/E- 前缀接口与枚举、UI 前缀统一大写(size_t/int32_t 不带 std::)。

add_library(Caelum STATIC
    impl/StringId.cpp
    impl/TextLayout.cpp
    impl/TextLayoutEngine.cpp
    impl/FontService.cpp
    impl/UILoader.cpp
    impl/AssetBinding.cpp
    impl/DrawList.cpp
    impl/PaintContext.cpp
    impl/Dispatcher.cpp
    impl/Root.cpp
    # 控件实现(含注册表/字段表)
    widgets/Image.cpp
    widgets/ImageWidget.cpp
    widgets/ImageAsset.cpp
    widgets/TextWidget.cpp
    widgets/Widget.cpp
    widgets/CanvasPanel.cpp
    widgets/FlexibleBox.cpp
    widgets/Button.cpp
    widgets/Panel.cpp
    widgets/Hyperlink.cpp
    widgets/RingLoader.cpp
    widgets/LoadingIndicator.cpp
    widgets/ProgressBar.cpp
    widgets/Checkbox.cpp
    widgets/RadioButton.cpp
    widgets/Slider.cpp
    widgets/TextInput.cpp
    widgets/TextView.cpp
    widgets/EditorView.cpp
    widgets/Grid.cpp
    widgets/StackPanel.cpp
    widgets/SizeBox.cpp
    widgets/ScaleBox.cpp
    widgets/SafeZone.cpp
    widgets/Border.cpp
    widgets/ScrollBox.cpp
    widgets/ListView.cpp
    widgets/TileView.cpp
    widgets/TreeView.cpp
    widgets/ComboBox.cpp
    widgets/UIWidgetRegistry.cpp
    # 模板引擎
    impl/UITemplateEngine.cpp
    # 布局
    layout/WidgetGeometry.cpp
    layout/Layout.cpp
    layout/Slot.cpp
    layout/FlexibleLayout.cpp
    layout/GridSlot.cpp
    # 多窗口 / 焦点 / 路由(补充方案)
    impl/UIWindow.cpp
    impl/UIWindowLoader.cpp
    impl/UIWindowManager.cpp
    impl/UIHandlerRegistry.cpp
    impl/UIRouter.cpp
    impl/UIMediaRouter.cpp
    impl/UIWindowBus.cpp
    impl/UIShortcut.cpp
    impl/UIManifest.cpp
    impl/UIApplication.cpp
)

# 对外头以 <caelum/...> 前缀包含: 对外 include 根为本目录的上一级.
target_include_directories(Caelum PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
# 资产集成(UIDesc codec/翻译器)经 InfraAssetApi(头文件接口); JSON 解析经
# InfraSerde. 资产对象文件仍由 Infra 伞形库聚合(见 infra/asset/CMakeLists).
target_link_libraries(Caelum PUBLIC InfraMath InfraString PlatformFont InfraAssetApi InfraSerde
    InfraTexture)
target_compile_features(Caelum PUBLIC cxx_std_23)

add_library(caelum::Caelum ALIAS Caelum)

if(MSVC)
    target_compile_options(Caelum PRIVATE /W4 /utf-8)
else()
    target_compile_options(Caelum PRIVATE -Wall -Wextra)
endif()
