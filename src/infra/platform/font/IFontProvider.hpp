// IFontProvider.hpp — 原生字体提供者接口(内部): 字体发现的小后端.
//
// 字体发现与窗口后端解耦: 窗口后端(SDL3 / 未来的 Win32 / Cocoa)只负责
// "宿主"一个 NativeFontProvider 并把字体原语委托给它. 各平台实现:
//   * CoreTextFontProvider   — macOS/iOS(CoreText, 纯 C API)
//   * WindowsFontProvider    — Windows(注册表枚举 + 家族匹配/回退链)
//   * NullFontProvider       — 无字体能力平台的占位(枚举为空、全不支持)
//   * (待实现) FontconfigFontProvider
//
// 本头为内部契约(后端作者使用), 引擎业务代码只面对 IFontManager.

#pragma once

#include <infra/platform/font/FontTypes.hpp>

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace infra::platform {

/**
 * @brief 字体提供者能力(与 AppCapabilities 的字体标志一一对应).
 */
struct FontProviderCapabilities {
    bool Enumeration{false};    ///< 是否支持系统字体枚举
    bool Matching{false};       ///< 是否支持家族/字重/样式匹配
    bool FallbackChain{false};  ///< 是否支持语言回退链
    bool VariableFonts{false};  ///< 是否能识别可变字体
};

/**
 * @brief 原生字体提供者: 查询系统字体数据库的唯一入口.
 * @note 线程契约: 枚举/匹配/回退须在主线程; revision 任意线程可读.
 */
class IFontProvider {
public:
    virtual ~IFontProvider() = default;

    /// @brief 提供者能力.
    [[nodiscard]] virtual FontProviderCapabilities capabilities() const noexcept = 0;

    /// @brief 枚举系统字体(含样式条目).
    [[nodiscard]] virtual std::vector<FontDescriptor> enumerateFonts() = 0;

    /// @brief 匹配字体(精确失败时走系统回退).
    [[nodiscard]] virtual FontMatchResult matchFont(FontMatchRequest const& Request) = 0;

    /// @brief 指定语言的系统回退链.
    [[nodiscard]] virtual std::vector<FontMatchResult> fallbackChain(std::string_view Language) = 0;

    /**
     * @brief 字体库版本号: 字体安装/卸载/变更时递增, 前端据此对账并发出
     *        FontDatabaseChanged 事件.
     */
    [[nodiscard]] virtual uint64_t revision() const noexcept = 0;
};

/**
 * @brief 创建当前平台的字体提供者(Apple=CoreText, Windows=注册表枚举,
 *        其余=Null 占位).
 * @return 提供者实例; 由窗口后端持有并委托.
 */
[[nodiscard]] std::unique_ptr<IFontProvider> createNativeFontProvider();

} // namespace infra::platform
