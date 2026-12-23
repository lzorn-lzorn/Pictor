// IGenericWindow.hpp — 窗口对象接口(A 方案 §2).
//
// GenericWindow 是前端窗口对象(平台无关): 封装后端窗口 token 之上的全部
// 窗口通用机制 —— 状态机 / 层级与 Z 序 / 焦点与激活 / 关系(父子·持有) /
// Surface 生命周期 / 跨线程命令队列 / 窗口间消息。UI 层(caelum UIWindow)
// 只保留 schema 机制与 UI 语义。
//
// 线程契约: 除 postCommand(任意线程)与 presentSurface(渲染线程)外,
// 全部调用须在主线程; 窗口对象指针不跨线程。

#pragma once
#include <infra/common/Export.hpp>

#include <infra/platform/ISurfaceManager.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace infra {

// ---- 跨线程窗口命令(冷路径; 类型化变体) ----
struct WindowCommand {
    enum class EKind : uint8_t {
        SetTitle, SetBounds, Show, Hide, Minimize, Maximize, Restore, Raise,
        SetLayer, SetZOrder, Destroy, Publish, Send,
    };
    WindowRef Target{0xFFFFFFFFu};   ///< 目标窗口(postCommand 时填充)
    EKind Kind{EKind::Show};
    std::string A;       // SetTitle: 标题; Publish/Send: payload
    std::string B;       // Publish: topic; Send: 目标 key
    Rectangle Rect{};    // SetBounds
    int32_t I32{0};      // SetZOrder
    EWindowLayer Layer{EWindowLayer::Normal};   // SetLayer
};

// ---- 窗口级消息(窗口间通信) ----
struct WindowMessage {
    std::string Topic;
    std::string Payload;
    uint32_t Sender{0xFFFFFFFFu};
};

// 窗口对象接口.
class IGenericWindow
{
public:
    virtual ~IGenericWindow() = default;

    // ---- 身份与关系 ----
    [[nodiscard]] virtual WindowRef ref() const noexcept = 0;
    [[nodiscard]] virtual EWindowRelationship relationship() const noexcept = 0;
    [[nodiscard]] virtual WindowRef parentRef() const noexcept = 0;

    // ---- 状态机与生命周期 ----
    [[nodiscard]] virtual EGenericWindowState state() const noexcept = 0;
    [[nodiscard]] virtual bool requestClose() noexcept = 0;
    virtual void destroy() noexcept = 0;

    // ---- 层级管理 ----
    virtual void setLayer(EWindowLayer Layer) noexcept = 0;
    [[nodiscard]] virtual EWindowLayer layer() const noexcept = 0;
    virtual void setZOrder(int32_t ZOrder) noexcept = 0;
    [[nodiscard]] virtual int32_t zOrder() const noexcept = 0;
    virtual void setAlwaysOnTop(bool Value) noexcept = 0;
    [[nodiscard]] virtual bool raise() noexcept = 0;

    // ---- 焦点与激活 ----
    [[nodiscard]] virtual bool isFocused() const noexcept = 0;
    virtual void requestActivation(bool UserGesture) noexcept = 0;
    virtual void setFocusPolicy(EFocusPolicy Value) noexcept = 0;

    // ---- Surface 封装(窗口拥有呈现面生命周期) ----
    [[nodiscard]] virtual SurfaceRef createSurface(SurfaceDescriptor const& Desc) noexcept = 0;
    virtual void destroySurface() noexcept = 0;
    [[nodiscard]] virtual bool presentSurface() noexcept = 0;
    [[nodiscard]] virtual SurfaceInfo surfaceInfo() const noexcept = 0;

    // ---- 窗口间通信 ----
    virtual void publish(std::string_view Topic, std::string Payload) noexcept = 0;
    virtual void send(WindowRef Target, std::string Payload) noexcept = 0;
    using MessageHandler = std::function<void(WindowMessage const&)>;
    virtual void setMessageHandler(MessageHandler Handler) = 0;

    // ---- 关闭否决(处理器返回 false 阻止关闭; 缺省放行) ----
    using CloseHandler = std::function<bool()>;
    virtual void setCloseHandler(CloseHandler Handler) = 0;

    // ---- 多线程与异步 ----
    [[nodiscard]] virtual bool postCommand(WindowCommand Command) noexcept = 0;

    // ---- 状态快照与原生句柄 ----
    [[nodiscard]] virtual WindowState stateSnapshot() const noexcept = 0;
    [[nodiscard]] virtual NativeWindowHandle nativeHandle() const noexcept = 0;
};

} // namespace infra
