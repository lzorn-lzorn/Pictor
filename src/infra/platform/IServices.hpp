#pragma once

#include <infra/math/Geometry.hpp>
#include <infra/platform/PlatformTypes.hpp>

#include <string>
#include <string_view>

namespace infra {

// ============================ 光标 =========================================

/**
 * @brief 系统光标形状(映射到各平台内建光标).
 */
enum class ECursorShape : uint8_t {
    Arrow,                    ///< 默认箭头
    IBeam,                    ///< 文本编辑
    Hand,                     ///< 链接手型
    ResizeHorizontal,         ///< 水平调整
    ResizeVertical,           ///< 垂直调整
    ResizeDiagonalForward,    ///< 斜向调整(左上-右下)
    ResizeDiagonalBackward,   ///< 斜向调整(右上-左下)
    Crosshair,                ///< 十字
    Wait,                     ///< 等待
    NotAllowed,               ///< 禁止
    SizeAll,                  ///< 四向移动
};

// ============================ 接口 =========================================

/**
 * @brief 窗口系统服务: 剪贴板 / IME 会话 / 光标管理.
 * @note 线程契约: 全部调用须在主线程(移动端 UI 线程); 失败以 bool + lastError() 表达.
 */
class IServices {
public:
    virtual ~IServices() = default;

    // ---- 剪贴板 ----

    /// @brief 写入文本剪贴板(UTF-8); 失败返回 false.
    virtual bool setClipboardText(std::string_view Text) noexcept = 0;

    /**
     * @brief 读取文本剪贴板(UTF-8); 失败/为空返回空串并设置 lastError.
     * @note 移动端读取可能触发系统权限提示.
     */
    [[nodiscard]] virtual std::string getClipboardText() noexcept = 0;

    /// @brief 剪贴板中是否有文本.
    [[nodiscard]] virtual bool hasClipboardText() noexcept = 0;

    // ---- IME 会话 ----

    /**
     * @brief 开始文本输入会话(组合态经 TextEditing/TextInput 事件到达).
     * @param Window 目标窗口
     * @param CaretRect 光标区域(窗口本地逻辑点), 用于候选框定位
     * @return 开始成功返回 true; 能力不支持返回 Unsupported.
     */
    virtual bool startTextInput(WindowRef Window, Rectangle CaretRect) noexcept = 0;

    /// @brief 结束文本输入会话.
    virtual bool stopTextInput(WindowRef Window) noexcept = 0;

    /// @brief 该窗口的文本输入会话是否活跃.
    [[nodiscard]] virtual bool isTextInputActive(WindowRef Window) const noexcept = 0;

    /// @brief 更新候选框跟随的光标区域.
    virtual bool setCaretRect(WindowRef Window, Rectangle CaretRect) noexcept = 0;

    // ---- 光标 ----

    /// @brief 显示/隐藏系统光标(桌面端; 移动端为 no-op).
    virtual bool showCursor(bool Show) noexcept = 0;

    /// @brief 系统光标当前是否可见.
    [[nodiscard]] virtual bool isCursorVisible() noexcept = 0;

    /// @brief 设置系统光标形状.
    virtual bool setCursorShape(ECursorShape Shape) noexcept = 0;

    /**
     * @brief 将光标跳转到窗口内指定位置(桌面端).
     * @param Window 目标窗口
     * @param X 窗口本地逻辑 x
     * @param Y 窗口本地逻辑 y
     * @return 成功返回 true; 能力不支持返回 Unsupported.
     */
    virtual bool warpPointer(WindowRef Window, int32_t X, int32_t Y) noexcept = 0;

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& lastError() const noexcept = 0;
};

} // namespace infra
