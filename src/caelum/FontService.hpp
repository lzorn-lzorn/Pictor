// FontService.hpp — 文本服务(__ui FontService 的收编).
//
// 排版(整形/度量/换行)经 infra/platform/font 的 FontTextBackend(FreeType +
// HarfBuzz 低层封装); 本服务持有灰度字形图集页(1024² RGBA8)并经
// IUIRenderer 创建/更新/销毁 —— 图集纹理随服务关闭失效.
// 线程契约: 全部调用在主线程. 图集上传**可发生在活动帧内**(文本控件的
// 惰性字形重建位于 Root::frame 的帧区间, 评审 2026-12-22 P1-4), 因此
// IUIRenderer 实现必须对帧内纹理创建/更新/销毁做线程安全队列化(mirfak
// 后端经渲染线程命令通道保证); initialize/shutdown 仍须在渲染器无帧时
// 进行; 设备丢失经 invalidateAtlases 销毁并重建图集(字体句柄保留).

#pragma once

#include <caelum/IRenderer.hpp>
#include <caelum/TextLayout.hpp>

#include <infra/platform/font/FontTextBackend.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

// 字体句柄: 直接复用 infra 平台层句柄(低层封装经 infra/platform/font).
using FontHandle = infra::platform::FontHandle;

class TextLayoutEngine;

/**
 * @brief 独立于控件的单线程文本服务(单例).
 */
class FontService
{
public:
    static FontService& self();

    /**
     * @brief 绑定渲染器(图集纹理的创建/更新/销毁通道).
     * @note 同渲染器重复调用幂等; 换渲染器须先 shutdown.
     */
    void initialize(IUIRenderer& Renderer);
    [[nodiscard]] bool isInitialized() const noexcept;
    void shutdown() noexcept;

    /**
     * @brief 设备丢失/渲染器重建后调用(评审 P1-4): 销毁全部图集纹理并
     *        清空字形缓存 —— 后续 createTextLayout 自动重新光栅化+上传;
     *        字体句柄与回退链保留.
     * @note 须在渲染器可用时调用(销毁经绑定的 IUIRenderer::destroyTexture).
     */
    void invalidateAtlases();

    FontService(FontService const&) = delete;
    FontService& operator=(FontService const&) = delete;
    FontService(FontService&&) = delete;
    FontService& operator=(FontService&&) = delete;

    /**
     * @brief 加载 Unicode 字体的第零个字体面; 相同路径共享句柄.
     * @note 未初始化时抛 logic_error.
     */
    [[nodiscard]] FontHandle loadFont(std::string const& Path);

    /**
     * @brief 为主字体注册回退链(句柄必须属于本服务, 不得包含主字体自身).
     */
    void setFallbackFonts(FontHandle Font, std::vector<FontHandle> Fallbacks);

    /**
     * @brief 为有效的 UTF-32 文本创建排版, 所有簇和光标偏移均为码点索引.
     * @note 换行符和 CRLF 会创建新行; 自动换行保留空白并在空格/制表符/
     *       Unicode 空白的簇安全边界处换行, 过长的单词允许溢出、不拆簇;
     *       灰度字形采用白色 RGBA8 覆盖率, 彩色 BGRA 字形转为直通 RGBA8;
     *       固定尺寸字形按最近尺寸读取并缩放, 缓存在 1024 × 1024 图集页中;
     *       度量基于字形推进距离, 不包含斜体或变音符号的墨迹外伸部分.
     * @param Font 本服务加载的字体句柄.
     * @param UTF32 待布局的有效 UTF-32 文本(存储须在调用期间有效).
     * @param Size 逻辑字号, 范围 (0, 256].
     * @param PixelScale 逻辑单位到像素的缩放系数(须有限且为正;
     *                   Size × PixelScale ≤ 512 像素).
     * @param MaxWidth 自动换行的最大逻辑宽度(有限非负; 0 = 不换行).
     * @return 拥有字形/度量/光标数据的排版; 图集纹理依赖本服务存活.
     */
    [[nodiscard]] TextLayout createTextLayout(FontHandle Font, std::u32string_view UTF32,
                                              float Size, float PixelScale = 1.0f,
                                              float MaxWidth = 0.0f);

    // ---- 全局默认配置/字体/回退: 引擎在 initialize 后写入, 文本控件默认读取 ----
    void setDefaultFont(FontHandle Value) noexcept;
    [[nodiscard]] FontHandle defaultFont() const noexcept;
    void setDefaultFallbackFonts(std::vector<FontHandle> Value);
    [[nodiscard]] std::vector<FontHandle> const& defaultFallbackFonts() const noexcept;

    // 创建文字排版引擎(用全局默认字体/回退初始化; 供 TextWidget 等文本控件使用).
    [[nodiscard]] std::unique_ptr<TextLayoutEngine> createTextLayoutEngine();

private:
    FontService() = default;
    ~FontService() noexcept;
    void checkInitialized() const;

    struct Impl;
    std::unique_ptr<Impl> State;
    FontHandle DefaultFont{};
    std::vector<FontHandle> DefaultFallbacks;
};

} // namespace caelum::ui
