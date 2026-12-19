// IFontManager.hpp — 系统字体子模块接口: 枚举 / 匹配 / 回退链.
//
// 职责边界(与 GenericApplication 其余子模块一致):
//   * 本接口只回答"系统里有什么字体、这个需求该用哪个文件" —— 字体发现;
//   * 字体文件解析(度量/轮廓)、整形(复杂脚本/Bidi)、光栅化与排版属于
//     字体文本后端(FontTextBackend, FreeType / HarfBuzz, 同目录).
//
// 系统字体库变更(安装/卸载字体)经事件队列以 FontDatabaseChanged 事件
// 通知: 后端维护字体库版本号, 前端在 pump 期间对账并发出事件 —— 与
// 显示器热插拔同一模式, 逻辑平台无关、可被 Mock 后端测试.

#pragma once

#include <infra/platform/PlatformTypes.hpp>
#include <infra/platform/font/FontTypes.hpp>

#include <string_view>
#include <vector>

namespace infra {

/**
 * @brief 系统字体管理器: 字体枚举、系统字体匹配与语言回退链.
 * @note 线程契约: 全部调用须在主线程; 结果为值拷贝(字体集合为冷路径,
 *       枚举一次通常数百条, 引擎侧自行缓存).
 * @note 无字体能力的后端(headless/未实现平台)能力标志为 false,
 *       枚举返回空、匹配返回空结果 —— 引擎应降级为"仅随包字体".
 */
class IFontManager {
public:
    virtual ~IFontManager() = default;

    /**
     * @brief 枚举系统已安装字体(含样式条目).
     * @return 字体描述列表(家族名/样式/字重/路径); 无字体能力或失败时为空
     *         并设置 lastError.
     */
    [[nodiscard]] virtual std::vector<FontDescriptor> enumerateSystemFonts() noexcept = 0;

    /**
     * @brief 按家族/字重/样式匹配系统字体, 精确失败时走系统回退.
     * @param Request 匹配请求(FamilyName 为空时直接走回退链)
     * @return 匹配结果; 失败时 FamilyName 为空并设置 lastError.
     */
    [[nodiscard]] virtual FontMatchResult matchFont(FontMatchRequest const& Request) noexcept = 0;

    /**
     * @brief 查询指定语言的系统回退链(当请求字体缺失字形时按序尝试).
     * @param Language BCP-47 语言标签(空 = 系统默认)
     * @return 回退字体列表(IsFallback=true); 无回退能力时为空并设置 lastError.
     */
    [[nodiscard]] virtual std::vector<FontMatchResult> fallbackChain(std::string_view Language) noexcept = 0;

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& lastError() const noexcept = 0;
};

} // namespace infra
