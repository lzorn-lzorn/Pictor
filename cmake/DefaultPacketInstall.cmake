# =============================================================================
# DefaultPacketInstall.cmake — Pictor 默认打包安装策略(唯一替换点)
# =============================================================================
#
# 本文件集中承载"打包/安装"的全部策略, 不散落到各模块 CMakeLists:
#   1. App 元数据(名字/版本/发行商/图标)与 PictorAppInfo.hpp 生成头注入;
#   2. 目标改名(宿主/看门狗跟随 PICTOR_APP_NAME)+ 运行期可见名字的编译注入;
#   3. 图标: Windows .rc 嵌入 exe; Linux .desktop + hicolor PNG; macOS .icns 随包;
#   4. install() 规则 —— 目标安装树布局:
#        <prefix>/
#        ├─ bin/        宿主 + 看门狗
#        ├─ lib/        引擎/游戏动态库 + 第三方共享运行库(SDL3 等)
#        ├─ assets/     内容资产(只读基线, 热更覆盖层在其上叠加)
#        ├─ config/     default.toml 只读模板
#        ├─ logs/       占位目录(生产建议重定向到用户目录, 见 config 模板注释)
#        ├─ licenses/   项目与第三方许可证文本
#        └─ share/      (仅 Linux) .desktop 与 hicolor 图标(平台标准位置)
#   5. 动态库查找的安装期修正: macOS @loader_path / Linux $ORIGIN rpath,
#      Windows 由宿主启动时 SetDllDirectory(<exe>/../lib) 解决(见 HostRunner);
#   6. CPack 跨平台打包(TGZ/ZIP 兜底 + NSIS/DEB/DragNDrop 按工具可用性启用).
#
# 替换策略: 根 CMakeLists 的 PICTOR_PACKAGE_SCRIPT 指向本文件; 需要整体切换
# 打包方案(不同布局 / 不同安装器 / 不同组件拆分)时, 复制本文件改完换名,
# 改一行 PICTOR_PACKAGE_SCRIPT 即可, 各模块与根 CMakeLists 零改动.
#
# 输入(cache 变量, configure 时用 -D 覆盖):
#   PICTOR_APP_NAME      显示名, 默认 "Pictor"(窗口标题/包名/desktop Name)
#   PICTOR_APP_VENDOR    发行商, 默认 "Pictor"
#   PICTOR_APP_VERSION   语义版本, 默认 "0.1.0"
#   PICTOR_APP_DATA_DIR  用户数据目录名, 默认 = 规范化后的 APP_NAME
#   PICTOR_APP_ICON      Windows .ico 图标路径, 默认 assets/appicon.ico
#                        (Linux PNG / macOS ICNS 从 assets/icons/ 取同名派生物)
#   PICTOR_ASSETS_DIR    资产源目录, 默认 assets
#
# 注意: 本文件在根 CMakeLists 所有 add_subdirectory 之后 include, 因此可以
# 直接引用所有模块目标; 若目标因 PICTOR_BUILD_HOST / PICTOR_WITH_ENGINE 未
# 创建, 相关规则按 TARGET 存在性自动跳过.
# =============================================================================

# ---------------------------------------------------------------------------
# §1 输入变量与规范化
# ---------------------------------------------------------------------------
set(PICTOR_APP_NAME    "Pictor"   CACHE STRING "应用显示名(窗口标题/包名)")
set(PICTOR_APP_VENDOR  "Pictor"   CACHE STRING "发行商/组织名")
set(PICTOR_APP_VERSION "0.1.0"    CACHE STRING "语义版本 x.y.z")
set(PICTOR_APP_ICON    "${CMAKE_CURRENT_SOURCE_DIR}/assets/appicon.ico" CACHE FILEPATH
    "Windows 应用图标(.ico); Linux 用 assets/icons/appicon.png, macOS 用 appicon.icns")
set(PICTOR_ASSETS_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/assets" CACHE PATH "资产源目录")
set(PICTOR_APP_DATA_DIR "" CACHE STRING "用户数据目录名(空 = 规范化后的 APP_NAME)")

# 规范化辅助: 显示名 → 文件系统/进程安全基名(小写字母数字与连字符).
function(_pictor_sanitize_name InName OutVar)
    string(TOLOWER "${InName}" _san)
    string(REGEX REPLACE "[^a-z0-9]+" "-" _san "${_san}")
    string(REGEX REPLACE "^-+|-+$" "" _san "${_san}")
    if(_san STREQUAL "")
        set(_san "app")
    endif()
    set(${OutVar} "${_san}" PARENT_SCOPE)
endfunction()

_pictor_sanitize_name("${PICTOR_APP_NAME}" PICTOR_APP_EXE_NAME)
if(PICTOR_APP_DATA_DIR STREQUAL "")
    set(PICTOR_APP_DATA_DIR "${PICTOR_APP_EXE_NAME}")
endif()

# 显示名进入 C++ 编译定义时剥离引号/反斜杠, 避免破坏源文本.
string(REPLACE "\"" "" PICTOR_APP_NAME_SAFE "${PICTOR_APP_NAME}")
string(REPLACE "\\" "" PICTOR_APP_NAME_SAFE "${PICTOR_APP_NAME_SAFE}")

# 默认安装前缀收敛到构建目录(而非系统 /usr/local), 便于本地验证安装树.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install" CACHE PATH
        "安装树根目录" FORCE)
endif()

set(PICTOR_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")

# ---------------------------------------------------------------------------
# §2 AppInfo 生成头(运行期可见应用元数据的唯一来源)
# ---------------------------------------------------------------------------
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/templates/PictorAppInfo.hpp.in"
    "${PICTOR_GENERATED_DIR}/PictorAppInfo.hpp" @ONLY)

foreach(_appinfo_target IN ITEMS Pictor Engine Game)
    if(TARGET ${_appinfo_target})
        target_include_directories(${_appinfo_target} PRIVATE ${PICTOR_GENERATED_DIR})
    endif()
endforeach()

# ---------------------------------------------------------------------------
# §3 目标改名 + 运行期名字注入
# ---------------------------------------------------------------------------
# 宿主与看门狗可执行文件跟随应用名; 测试经 $<TARGET_FILE:...> 引用, 不受影响.
if(TARGET Pictor)
    set_target_properties(Pictor PROPERTIES OUTPUT_NAME "${PICTOR_APP_EXE_NAME}")
    # macOS 死亡重启命令行(Watchdog 用)与看门狗定位用真实产物名注入.
    target_compile_definitions(PlatformOs PRIVATE
        PICTOR_APP_EXE_NAME="$<TARGET_FILE_NAME:Pictor>")
endif()

if(TARGET PictorWatchdog)
    set_target_properties(PictorWatchdog PROPERTIES
        OUTPUT_NAME "${PICTOR_APP_EXE_NAME}Watchdog")
    target_compile_definitions(InfraWatchdogClient PRIVATE
        PICTOR_WATCHDOG_EXE_NAME="$<TARGET_FILE_NAME:PictorWatchdog>")
endif()

# 窗口标题等显示名: 注入宿主(PICTOR_CUSTOM_MAIN 路径下宿主直链 InfraDriver)
# 与根模块(引擎路径 A 与自驱动路径 B 双覆盖).
foreach(_root_module IN ITEMS Pictor Engine Game)
    if(TARGET ${_root_module})
        target_compile_definitions(${_root_module} PRIVATE
            PICTOR_APP_NAME="${PICTOR_APP_NAME_SAFE}")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# §4 图标
# ---------------------------------------------------------------------------
if(WIN32)
    # .rc 资源(图标 + VERSIONINFO)打进宿主 exe.
    # 注意: rc.exe 把 "\a" 之类反斜杠序列当转义, 路径必须用正斜杠。
    file(TO_NATIVE_PATH "${PICTOR_APP_ICON}" PICTOR_APP_ICON_NATIVE)
    string(REPLACE "\\" "/" PICTOR_APP_ICON_NATIVE "${PICTOR_APP_ICON_NATIVE}")
    string(REPLACE "." "," PICTOR_APP_VERSION_CSV "${PICTOR_APP_VERSION}")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/templates/PictorIcon.rc.in"
        "${PICTOR_GENERATED_DIR}/PictorIcon.rc" @ONLY)
    if(TARGET Pictor)
        target_sources(Pictor PRIVATE "${PICTOR_GENERATED_DIR}/PictorIcon.rc")
    endif()
endif()

if(UNIX AND NOT APPLE)
    # Linux: .desktop + hicolor PNG(Exec 指向安装树绝对路径; 重定位需重生成).
    set(PICTOR_DESKTOP_EXEC "${CMAKE_INSTALL_PREFIX}/bin/${PICTOR_APP_EXE_NAME}")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/templates/pictor.desktop.in"
        "${PICTOR_GENERATED_DIR}/${PICTOR_APP_EXE_NAME}.desktop" @ONLY)
endif()

# ---------------------------------------------------------------------------
# §5 动态库查找的安装期修正
# ---------------------------------------------------------------------------
# 引擎/游戏模块装进 lib/, 与构建树(平铺 bin/)不同, 需为安装形态写死
# 相对 rpath: macOS @loader_path / Linux $ORIGIN —— 第三方共享库(SDL3 等)
# 与模块同置 lib/ 即可解析. Windows 无 rpath 概念, 由宿主启动时把
# <exe>/../lib 加入 DLL 搜索路径(见 src/infra/launcher/host/HostRunner.cpp).
if(APPLE)
    set(_pictor_install_rpath "@loader_path")
    set(_pictor_install_name_dir "@rpath")
elseif(UNIX)
    set(_pictor_install_rpath "$ORIGIN")
    unset(_pictor_install_name_dir)
endif()

foreach(_pictor_module IN ITEMS Engine Game)
    if(TARGET ${_pictor_module})
        set_target_properties(${_pictor_module} PROPERTIES
            INSTALL_RPATH "${_pictor_install_rpath}")
        if(_pictor_install_name_dir)
            set_target_properties(${_pictor_module} PROPERTIES
                INSTALL_NAME_DIR "${_pictor_install_name_dir}")
        endif()
    endif()
endforeach()

# ---------------------------------------------------------------------------
# §6 install() 规则 —— 目标安装树布局
# ---------------------------------------------------------------------------
# Component: Runtime(可执行/动态库)/ Assets / Config / Logs / Licenses /
#            Desktop(仅 Linux). CPack 默认聚合单包(见 §7).
if(PICTOR_BUILD_HOST)
    install(TARGETS Pictor PictorWatchdog
        RUNTIME DESTINATION bin
        COMPONENT Runtime)
endif()

# 引擎/游戏模块 + 第三方共享运行库 → lib/.
if(PICTOR_WITH_ENGINE AND TARGET Engine)
    install(TARGETS Engine
        RUNTIME DESTINATION lib
        LIBRARY DESTINATION lib
        COMPONENT Runtime)
    # Engine 的传递共享依赖(SDL3 等; 不含 Engine 自身).
    install(FILES $<TARGET_RUNTIME_DLLS:Engine>
        DESTINATION lib
        COMPONENT Runtime)
endif()

if(TARGET Game)
    install(TARGETS Game
        RUNTIME DESTINATION lib
        LIBRARY DESTINATION lib
        COMPONENT Runtime)
    if(NOT PICTOR_WITH_ENGINE)
        # 路径 B(无引擎): Game 内嵌核心, 其传递共享依赖在此收口.
        install(FILES $<TARGET_RUNTIME_DLLS:Game>
            DESTINATION lib
            COMPONENT Runtime)
    endif()
endif()

# SDL3 以 SDL_SHARED 构建时, macOS 上 RUNTIME_DLLS 可能漏掉它(框架式
# 链接), 显式补装; install_name 为 @rpath/libSDL3.0.dylib, 与 §5 的
# @loader_path 配合即可解析. Windows 上由宿主 SetDllDirectory 兜底.
if(SDL_SHARED AND TARGET SDL3::SDL3)
    install(FILES $<TARGET_FILE:SDL3::SDL3>
        DESTINATION lib
        COMPONENT Runtime)
endif()

# 资产(只读基线; 排除 macOS 目录噪声).
install(DIRECTORY "${PICTOR_ASSETS_DIR}/"
    DESTINATION assets
    COMPONENT Assets
    PATTERN ".DS_Store" EXCLUDE)

# 配置模板.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/config/"
    DESTINATION config
    COMPONENT Config)

# logs 占位目录(生产环境建议经 config 模板重定向到用户目录).
install(DIRECTORY DESTINATION logs COMPONENT Logs)

# 许可证.
install(FILES LICENSE
    DESTINATION licenses
    COMPONENT Licenses
    RENAME Pictor-LICENSE.txt)
install(FILES docs/THIRD-PARTY-NOTICES.md
    DESTINATION licenses
    COMPONENT Licenses)

# Linux 桌面集成.
if(UNIX AND NOT APPLE)
    install(FILES "${PICTOR_GENERATED_DIR}/${PICTOR_APP_EXE_NAME}.desktop"
        DESTINATION share/applications
        COMPONENT Desktop)
    install(FILES "${PICTOR_ASSETS_DIR}/icons/appicon.png"
        DESTINATION share/icons/hicolor/256x256/apps
        COMPONENT Desktop
        RENAME "${PICTOR_APP_EXE_NAME}.png")
endif()

# ---------------------------------------------------------------------------
# §7 CPack —— 跨平台打包
# ---------------------------------------------------------------------------
set(CPACK_PACKAGE_NAME "${PICTOR_APP_EXE_NAME}")
set(CPACK_PACKAGE_VENDOR "${PICTOR_APP_VENDOR}")
set(CPACK_PACKAGE_VERSION "${PICTOR_APP_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "${PICTOR_APP_NAME} — Pictor 引擎应用")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "${PICTOR_APP_NAME}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_FILE_NAME
    "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}")
set(CPACK_VERBATIM_VARIABLES YES)

# 组件聚合为单包(组件机制保留: 未来可拆 SDK/Runtime 多包).
set(CPACK_COMPONENTS_ALL Runtime Assets Config Logs Licenses Desktop)
set(CPACK_COMPONENTS_GROUPING IGNORE)

# 生成器: 压缩包全平台兜底; 平台安装器按工具可用性启用.
# 注意: include(CPack) 后 CPACK_GENERATOR 会被模块的源码包配置段污染
# (set(CPACK_GENERATOR CPACK_SOURCE_GENERATOR) 且不恢复), 因此把期望值
# 固化到 PICTOR_CPACK_GENERATORS 供状态输出/外部消费.
set(PICTOR_CPACK_GENERATORS "TGZ")
if(WIN32)
    set(PICTOR_CPACK_GENERATORS "ZIP")
    find_program(PICTOR_NSIS_EXECUTABLE makensis)
    if(PICTOR_NSIS_EXECUTABLE)
        list(APPEND PICTOR_CPACK_GENERATORS "NSIS")
        set(CPACK_NSIS_MUI_ICON "${PICTOR_APP_ICON}")
        set(CPACK_NSIS_MUI_UNIICON "${PICTOR_APP_ICON}")
        set(CPACK_NSIS_DISPLAY_NAME "${PICTOR_APP_NAME}")
    endif()
elseif(APPLE)
    find_program(PICTOR_HDIUTIL_EXECUTABLE hdiutil)
    if(PICTOR_HDIUTIL_EXECUTABLE)
        list(APPEND PICTOR_CPACK_GENERATORS "DragNDrop")
    endif()
else()
    find_program(PICTOR_DPKG_EXECUTABLE dpkg)
    if(PICTOR_DPKG_EXECUTABLE)
        list(APPEND PICTOR_CPACK_GENERATORS "DEB")
        set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${PICTOR_APP_VENDOR}")
        set(CPACK_DEBIAN_PACKAGE_SECTION "games")
    endif()
endif()
set(CPACK_GENERATOR "${PICTOR_CPACK_GENERATORS}")

include(CPack)

message(STATUS "[packaging] 应用: ${PICTOR_APP_NAME} ${PICTOR_APP_VERSION}"
               " (exe=${PICTOR_APP_EXE_NAME})")
message(STATUS "[packaging] 安装前缀: ${CMAKE_INSTALL_PREFIX}")
message(STATUS "[packaging] CPack 生成器: ${PICTOR_CPACK_GENERATORS}")
