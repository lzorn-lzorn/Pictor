# Engine — 引擎动态库(可选; PICTOR_WITH_ENGINE=OFF 时不构建)
#
# 模块形态: SHARED —— 内嵌基础模块(Infra/Platform/Rhi/Mirfak/Caelum 静态核心
# 的唯一所有者), 导出 C++ API(WINDOWS_EXPORT_ALL_SYMBOLS, 同工具链消费)与
# C 链接根入口 PictorRootEntry(见 EngineEntry.cpp).
#
# 职责: 模块体系(Initializer/ModuleManager)+ 内置模块(renderer/ui)+
# 运行时加载游戏模块(game.dll, ISubModule 生命周期). 底层底座(内存/日志/
# 任务池/窗口/RHI)由 infra/launcher/driver 的 InfraDriver 在引擎之前启动, 引擎经
# 引用消费, 不再拥有这些服务.
#
# 构建模式(本文件只做【整合】, 不直接链接任何外部库):
#   * 每个内部目标在自己目录的 CMakeLists 中链接自己需要的库, 各自链接各自的;
#   * 窗口/事件/RHI 已移入 InfraDriver(infra/driver), RendererSubsystem 只
#     负责 mirfak 渲染服务与帧输入翻译;
#   * Game(游戏模块)由 ModuleManager 运行时加载(不再链接进本目标).

add_subdirectory(ui)
add_subdirectory(asset)

add_library(Engine SHARED
    Engine.cpp
    EngineEntry.cpp
    initializer/Initializer.cpp
    module/ModuleManager.cpp
    module/RenderModule.cpp
    module/UiModule.cpp
    renderer/RendererSubsystem.cpp
)

target_include_directories(Engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# 游戏模块真实文件名按目标产物注入(不硬编码 Windows 后缀).
target_compile_definitions(Engine PRIVATE
    PICTOR_GAME_MODULE_NAME="$<TARGET_FILE_NAME:Game>")

# 同工具链 C++ 消费快路径: Windows 导出全部符号(宿主/游戏经导入库链接)
set_target_properties(Engine PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

# 静态核心只内嵌在 Engine.dll —— 依赖全部 PRIVATE: PUBLIC 依赖会把静态库
# 传播到消费方(Game.dll)的链接行, 造成静态核心/game 单例被复制两份。
# 消费方(Game/宿主)只链接 Engine 导入库; 头文件路径经上方 PUBLIC include
# (src 根)覆盖全部 <infra/...>/<mirfak/...>/<caelum/...> 前缀。
# —— 静态核心与导出表 ——
# 静态核心默认被"引擎自身引用到的对象"拉入 Engine.dll; 引擎自身不引用、但
# 游戏模块会用到的实现(UI 控件、场景/即时 UI、图片解码)不会进入 DLL, 也就
# 无法导出 —— 对这些库整库并入(WHOLE_ARCHIVE), 配合 PICTOR_CORE_EXPORT 标注
# 进入导出表。其余核心库仍按普通静态链接(只拉被引用对象)。
# 注意: WHOLE_ARCHIVE 只用于不与其它归档内容重叠的库(Infra 伞形库/InfraLogger
# 内含 OBJECT 库对象副本, 整库并入会 LNK2005 重复定义, 不在此列)。
target_link_libraries(Engine PRIVATE
    Rhi GenericPlatform EngineUi EngineAsset
    MirfakCore MirfakRDG MirfakShaders MirfakMaterial MirfakRender MirfakOffline
    InfraDriver InfraModuleLoader Infra)

foreach(_dep IN ITEMS Caelum InfraTexture MirfakScene MirfakUI InfraLogger EngineAsset)
    target_link_libraries(Engine PRIVATE $<LINK_LIBRARY:WHOLE_ARCHIVE,${_dep}>)
endforeach()
target_compile_features(Engine PUBLIC cxx_std_23)

# —— 消费方使用需求契约(EngineUsage) ——
# 消费方(Game.dll)只链接 Engine 导入库, 符号来自 Engine.dll; 编译期仍须与
# 引擎使用同一组宏/选项:
#   * 内存开关(InfraMemory INTERFACE_COMPILE_DEFINITIONS): 影响头文件内
#     inline constexpr —— 与引擎不一致即 ODR 违规;
#   * Vulkan 平台宏(Rhi): <infra/rhi/...> 头文件按它开关平台类型;
#   * /Zc:preprocessor(InfraSerde): LOG 宏的 __VA_OPT__ 需要;
#   * /arch:AVX2(InfraMath): 与引擎一致的 math 代码生成.
# 为什么是独立 INTERFACE 而不是 PUBLIC 链接: PUBLIC 会把静态核心本体一并
# 带给消费方, 导致单例(RenderService/Logger/分配器)在 DLL 间被复制两份.
add_library(EngineUsage INTERFACE)
target_include_directories(EngineUsage INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_definitions(EngineUsage INTERFACE
    $<TARGET_PROPERTY:InfraMemory,INTERFACE_COMPILE_DEFINITIONS>
    $<TARGET_PROPERTY:Rhi,INTERFACE_COMPILE_DEFINITIONS>)
target_compile_options(EngineUsage INTERFACE
    $<TARGET_PROPERTY:InfraMath,INTERFACE_COMPILE_OPTIONS>
    $<TARGET_PROPERTY:InfraSerde,INTERFACE_COMPILE_OPTIONS>)

if(MSVC)
    target_compile_options(Engine PRIVATE /W4 /utf-8)
else()
    target_compile_options(Engine PRIVATE -Wall -Wextra)
endif()

# —— 全局 operator new/delete 导出(进程内单一分配器) ——
# Engine 动态库链接 infra 分配器的全局 new/delete 覆盖层(StandardNewDelete.cpp);
# 路径 A 的 Game 动态库若使用运行时默认的 new, 跨 DLL 所有权转移(GameplaySubsystem
# 交注册表、游戏构造的 UI 树经 addChildToCanvas 移交等)会出现"一边分配、另一边
# 用 infra 分配器释放" → 堆损坏/分配器卡死。导出引擎侧 new/delete, 让消费方经
# 导入库统一走同一分配器。
#   Windows: 符号为 MSVC x64 修饰名(取自 StandardNewDelete.cpp.obj 的符号表),
#            经链接器 /EXPORT: 导出 —— 直接 dllexport 会与 <new> 声明冲突(C2375);
#   ELF/Mach-O: 定义已带 PICTOR_ALLOC_API(default 可见性, 见 infra/common/Export.hpp),
#             Game 链接 Engine 后经 DT_NEEDED / 两级命名空间解析到 Engine 的实现;
#             Linux 再加 -Bsymbolic-functions, 让 Engine 内部对 operator new 的
#             调用也钉到自身实现, 避免被全局符号介入反向覆盖。
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_link_options(Engine PRIVATE
        "/EXPORT:??2@YAPEAX_K@Z"                        # operator new(size_t)
        "/EXPORT:??_U@YAPEAX_K@Z"                       # operator new[](size_t)
        "/EXPORT:??2@YAPEAX_KPEAX@Z"                    # operator new(size_t, void*)
        "/EXPORT:??2@YAPEAX_KAEBUnothrow_t@std@@@Z"     # operator new(size_t, nothrow)
        "/EXPORT:??_U@YAPEAX_KAEBUnothrow_t@std@@@Z"    # operator new[](size_t, nothrow)
        "/EXPORT:??2@YAPEAX_KW4align_val_t@std@@@Z"     # operator new(size_t, align_val_t)
        "/EXPORT:??_U@YAPEAX_KW4align_val_t@std@@@Z"    # operator new[](size_t, align_val_t)
        "/EXPORT:??2@YAPEAX_KW4align_val_t@std@@AEBUnothrow_t@1@@Z"
        "/EXPORT:??_U@YAPEAX_KW4align_val_t@std@@AEBUnothrow_t@1@@Z"
        "/EXPORT:??3@YAXPEAX@Z"                         # operator delete(void*)
        "/EXPORT:??_V@YAXPEAX@Z"                        # operator delete[](void*)
        "/EXPORT:??3@YAXPEAX_K@Z"                       # operator delete(void*, size_t)
        "/EXPORT:??_V@YAXPEAX_K@Z"                      # operator delete[](void*, size_t)
        "/EXPORT:??3@YAXPEAXAEBUnothrow_t@std@@@Z"      # operator delete(void*, nothrow)
        "/EXPORT:??_V@YAXPEAXAEBUnothrow_t@std@@@Z"     # operator delete[](void*, nothrow)
        "/EXPORT:??3@YAXPEAXW4align_val_t@std@@@Z"      # operator delete(void*, align_val_t)
        "/EXPORT:??_V@YAXPEAXW4align_val_t@std@@@Z"     # operator delete[](void*, align_val_t)
        "/EXPORT:??3@YAXPEAX_KW4align_val_t@std@@@Z"    # operator delete(void*, size_t, align_val_t)
        "/EXPORT:??_V@YAXPEAX_KW4align_val_t@std@@@Z"   # operator delete[](void*, size_t, align_val_t)
        "/EXPORT:??3@YAXPEAXW4align_val_t@std@@AEBUnothrow_t@1@@Z"
        "/EXPORT:??_V@YAXPEAXW4align_val_t@std@@AEBUnothrow_t@1@@Z")
elseif(UNIX AND NOT APPLE)
    target_link_options(Engine PRIVATE "-Wl,-Bsymbolic-functions")
endif()
