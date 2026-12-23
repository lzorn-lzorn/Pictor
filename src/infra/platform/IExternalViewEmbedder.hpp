// IExternalViewEmbedder.hpp — 外部视图嵌入接口(A 方案 §2.7 / A5).
//
// 语义同 Flutter ExternalViewEmbedder / Dear ImGui Multi-Viewport 的"外部
// 内容嵌入宿主窗口"能力: 外部原生内容(HWND/NSView/子窗口)按矩形嵌入宿主
// 窗口, 与 UI 树按 ZOrder 合成。接口先行; SDL3 首期实现(子窗口嵌入)与
// Win32/Cocoa 原生实现随后端落地。

#pragma once
#include <infra/common/Export.hpp>

#include <infra/platform/PlatformTypes.hpp>

namespace infra {

// 嵌入描述(外部内容 → 宿主窗口矩形).
struct ExternalViewEmbedDescriptor {
    NativeWindowHandle NativeContent;   ///< 外部内容原生句柄(语义由 Backend 决定)
    Rectangle          Bounds{};        ///< 宿主窗口内目标矩形(逻辑点)
    float              ZOrder{0.0f};    ///< 与 UI 树的相对层次(预留)
    bool               HitTestable{true};
};

/**
 * @brief 外部视图嵌入器(注册到 IWindowManager; 与 ISurfaceProvider 同法).
 * @note 线程契约: 全部调用在主线程; 失败以 bool 表达.
 */
class IExternalViewEmbedder
{
public:
    virtual ~IExternalViewEmbedder() = default;

    /// @brief 嵌入外部内容; 返回嵌入 id(0 = 失败).
    [[nodiscard]] virtual uint64_t embed(WindowRef Host, ExternalViewEmbedDescriptor const& Desc) = 0;

    /// @brief 移动已嵌入内容.
    virtual bool move(WindowRef Host, uint64_t EmbedId, Rectangle Bounds) noexcept = 0;

    /// @brief 移除嵌入.
    virtual void remove(WindowRef Host, uint64_t EmbedId) noexcept = 0;
};

} // namespace infra
