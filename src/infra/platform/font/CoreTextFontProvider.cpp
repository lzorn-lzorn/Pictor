// CoreTextFontProvider.cpp — macOS/iOS 系统字体提供者(CoreText, 纯 C API).
//
// 只在本文件出现 CoreText/CoreFoundation 头(平台无关性边界):
//   * 枚举: CTFontManagerCopyAvailableFontFamilyNames → 每家族匹配描述符;
//   * 匹配: 家族 + 字重 + 斜体构造描述符 → CTFontDescriptorCreateMatchingFontDescriptor,
//           精确失败后取语言级回退链首项;
//   * 回退链: CTFontCopyDefaultCascadeListForLanguages;
//   * 变更通知: kCTFontManagerDidChangeFontNotification → 版本号原子递增,
//           前端 pump 期间对账后发出 FontDatabaseChanged 事件.
//
// 字重换算: CoreText 归一化 -1..1 ↔ CSS 数值字重(本模块的公共语义).

#include <infra/platform/font/IFontProvider.hpp>

#include <CoreFoundation/CoreFoundation.h>
#include <CoreText/CoreText.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>

namespace infra::platform {

namespace {

// ============================ CF 工具 ======================================

/// @brief CFString → UTF-8.
[[nodiscard]] std::string cfToUtf8(CFStringRef String) {
    if (!String) {
        return {};
    }
    CFIndex const Length = CFStringGetLength(String);
    CFIndex const MaxSize = CFStringGetMaximumSizeForEncoding(Length, kCFStringEncodingUTF8);
    std::string Out(static_cast<size_t>(MaxSize), '\0');
    CFIndex Used = 0;
    if (CFStringGetBytes(String, CFRangeMake(0, Length), kCFStringEncodingUTF8, 0, false,
                         reinterpret_cast<UInt8 *>(Out.data()), MaxSize, &Used)) {
        Out.resize(static_cast<size_t>(Used));
        return Out;
    }
    return {};
}

/// @brief UTF-8 → CFString(调用方负责 CFRelease).
[[nodiscard]] CFStringRef utf8ToCf(std::string_view Text) {
    return CFStringCreateWithBytes(kCFAllocatorDefault,
                                   reinterpret_cast<UInt8 const *>(Text.data()),
                                   static_cast<CFIndex>(Text.size()),
                                   kCFStringEncodingUTF8, false);
}

// ============================ 字重换算 =====================================

/// @brief CoreText 归一化字重(-1..1) → CSS 数值字重.
[[nodiscard]] uint16_t cssWeightFromCt(double Ct) noexcept {
    double const Css = Ct < 0.0 ? 400.0 * (1.0 + Ct) : 400.0 + 500.0 * Ct;
    double const Clamped = std::clamp(Css, 1.0, 1000.0);
    return static_cast<uint16_t>(std::lround(Clamped));
}

/// @brief CSS 数值字重 → CoreText 归一化字重.
[[nodiscard]] double ctWeightFromCss(uint16_t Css) noexcept {
    double const Weight = Css == 0 ? 400.0 : static_cast<double>(Css);
    return Weight >= 400.0 ? (Weight - 400.0) / 500.0 : -(400.0 - Weight) / 400.0;
}

// ============================ 字体变更通知 =================================

/// @brief 字体库版本号: 系统字体安装/卸载/变更时递增.
std::atomic<uint64_t> GFontRevision{0};

void fontChangeCallback(CFNotificationCenterRef, void *, CFStringRef,
                        void const *, CFDictionaryRef) {
    GFontRevision.fetch_add(1, std::memory_order_relaxed);
}

/// @brief 静态注册 CTFontManager 变更通知(进程生命周期内持续监听).
struct FontObserverRegistrar {
    FontObserverRegistrar() {
        CFNotificationCenterAddObserver(
            CFNotificationCenterGetLocalCenter(), nullptr, &fontChangeCallback,
            kCTFontManagerRegisteredFontsChangedNotification, nullptr,
            CFNotificationSuspensionBehaviorDeliverImmediately);
    }
};

FontObserverRegistrar GFontObserver;  // NOLINT: 仅副作用(注册观察者)

} // namespace

namespace {

class CoreTextFontProvider final : public IFontProvider {
public:
    [[nodiscard]] FontProviderCapabilities capabilities() const noexcept override {
        FontProviderCapabilities Caps;
        Caps.Enumeration   = true;
        Caps.Matching      = true;
        Caps.FallbackChain = true;
        Caps.VariableFonts = true;
        return Caps;
    }

    [[nodiscard]] std::vector<FontDescriptor> enumerateFonts() override {
        std::vector<FontDescriptor> Out;
        CFArrayRef const Families = CTFontManagerCopyAvailableFontFamilyNames();
        if (!Families) {
            return Out;
        }
        CFIndex const FamilyCount = CFArrayGetCount(Families);
        for (CFIndex Index = 0; Index < FamilyCount; ++Index) {
            CFStringRef const Family =
                static_cast<CFStringRef>(CFArrayGetValueAtIndex(Families, Index));
            // 家族级描述符 → 该家族全部字面描述符(每字重/样式一个)
            void const *AttrKeys[] = {kCTFontFamilyNameAttribute};
            void const *AttrValues[] = {Family};
            CFDictionaryRef const BaseAttrs = CFDictionaryCreate(
                kCFAllocatorDefault, AttrKeys, AttrValues, 1,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CTFontDescriptorRef const BaseDesc = CTFontDescriptorCreateWithAttributes(BaseAttrs);
            CFRelease(BaseAttrs);
            if (!BaseDesc) {
                continue;
            }
            CFArrayRef const Matched = CTFontDescriptorCreateMatchingFontDescriptors(BaseDesc, nullptr);
            CFRelease(BaseDesc);
            if (!Matched) {
                continue;
            }
            CFIndex const MatchCount = CFArrayGetCount(Matched);
            for (CFIndex M = 0; M < MatchCount; ++M) {
                CTFontDescriptorRef const Desc =
                    static_cast<CTFontDescriptorRef>(CFArrayGetValueAtIndex(Matched, M));
                FontDescriptor Font;
                if (fillFromDescriptor(Desc, Font)) {
                    Out.push_back(std::move(Font));
                }
            }
            CFRelease(Matched);
        }
        CFRelease(Families);
        return Out;
    }

    [[nodiscard]] FontMatchResult matchFont(FontMatchRequest const& Request) override {
        // ① 精确路径: 家族 + 字重 + 斜体
        if (!Request.FamilyName.empty()) {
            CFStringRef const Family = utf8ToCf(Request.FamilyName);
            double const CtWeight = ctWeightFromCss(Request.Weight);
            uint32_t const Symbolic = Request.Italic ? kCTFontTraitItalic : 0u;

            void const *TraitKeys[] = {kCTFontWeightTrait, kCTFontSymbolicTrait};
            CFNumberRef WeightNumber =
                CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &CtWeight);
            CFNumberRef SymbolicNumber =
                CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &Symbolic);
            void const *TraitValues[] = {WeightNumber, SymbolicNumber};
            CFDictionaryRef const Traits = CFDictionaryCreate(
                kCFAllocatorDefault, TraitKeys, TraitValues, 2,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CFRelease(WeightNumber);
            CFRelease(SymbolicNumber);

            void const *AttrKeys[] = {kCTFontFamilyNameAttribute, kCTFontTraitsAttribute};
            void const *AttrValues[] = {Family, Traits};
            CFDictionaryRef const Attrs = CFDictionaryCreate(
                kCFAllocatorDefault, AttrKeys, AttrValues, 2,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CFRelease(Traits);

            CTFontDescriptorRef const Desc = CTFontDescriptorCreateWithAttributes(Attrs);
            CFRelease(Attrs);
            CFRelease(Family);

            if (Desc) {
                CTFontDescriptorRef const Matched =
                    CTFontDescriptorCreateMatchingFontDescriptor(Desc, nullptr);
                CFRelease(Desc);
                if (Matched) {
                    FontMatchResult Result;
                    if (fillFromDescriptor(Matched, Result.Font)) {
                        Result.IsFallback = false;
                        CFRelease(Matched);
                        return Result;
                    }
                    CFRelease(Matched);
                }
            }
        }

        // ② 回退路径: 语言级系统回退链的首项
        std::vector<FontMatchResult> const Chain = fallbackChain(Request.Language);
        return Chain.empty() ? FontMatchResult{} : Chain.front();
    }

    [[nodiscard]] std::vector<FontMatchResult> fallbackChain(std::string_view Language) override {
        std::vector<FontMatchResult> Out;

        // 语言为空: 使用系统默认(语言参数与语言数组均传 NULL)
        CFStringRef const LangCf = Language.empty() ? nullptr : utf8ToCf(Language);
        CTFontRef const Font = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 0.0, LangCf);
        if (LangCf) {
            CFRelease(LangCf);
        }
        if (!Font) {
            return Out;
        }

        CFArrayRef Languages = nullptr;
        if (!Language.empty()) {
            void const *Values[] = {utf8ToCf(Language)};
            Languages = CFArrayCreate(kCFAllocatorDefault, Values, 1, &kCFTypeArrayCallBacks);
            CFRelease(static_cast<CFStringRef>(Values[0]));
        }
        CFArrayRef const Cascade = CTFontCopyDefaultCascadeListForLanguages(Font, Languages);
        if (Languages) {
            CFRelease(Languages);
        }
        CFRelease(Font);
        if (!Cascade) {
            return Out;
        }

        CFIndex const Count = CFArrayGetCount(Cascade);
        for (CFIndex Index = 0; Index < Count; ++Index) {
            CTFontDescriptorRef const Desc =
                static_cast<CTFontDescriptorRef>(CFArrayGetValueAtIndex(Cascade, Index));
            FontMatchResult Result;
            if (fillFromDescriptor(Desc, Result.Font)) {
                Result.IsFallback = true;
                Out.push_back(std::move(Result));
            }
        }
        CFRelease(Cascade);
        return Out;
    }

    [[nodiscard]] uint64_t revision() const noexcept override {
        return GFontRevision.load(std::memory_order_relaxed);
    }

private:
    /// @brief 从 CTFontDescriptor 填充公共描述; 无法得到家族名返回 false.
    [[nodiscard]] static bool fillFromDescriptor(CTFontDescriptorRef Desc,
                                                 FontDescriptor &Out) {
        if (CFStringRef const Family = static_cast<CFStringRef>(
                CTFontDescriptorCopyAttribute(Desc, kCTFontFamilyNameAttribute))) {
            Out.FamilyName = cfToUtf8(Family);
            CFRelease(Family);
        }
        if (Out.FamilyName.empty()) {
            return false;
        }
        if (CFStringRef const Style = static_cast<CFStringRef>(
                CTFontDescriptorCopyAttribute(Desc, kCTFontStyleNameAttribute))) {
            Out.StyleName = cfToUtf8(Style);
            CFRelease(Style);
        }
        if (CFDictionaryRef const Traits = static_cast<CFDictionaryRef>(
                CTFontDescriptorCopyAttribute(Desc, kCTFontTraitsAttribute))) {
            if (CFNumberRef const Weight = static_cast<CFNumberRef>(
                    CFDictionaryGetValue(Traits, kCTFontWeightTrait))) {
                double CtWeight = 0.0;
                CFNumberGetValue(Weight, kCFNumberDoubleType, &CtWeight);
                Out.Weight = cssWeightFromCt(CtWeight);
            }
            if (CFNumberRef const Symbolic = static_cast<CFNumberRef>(
                    CFDictionaryGetValue(Traits, kCTFontSymbolicTrait))) {
                uint32_t Bits = 0;
                CFNumberGetValue(Symbolic, kCFNumberSInt32Type, &Bits);
                Out.Italic    = (Bits & kCTFontTraitItalic) != 0;
                Out.Monospace = (Bits & kCTFontTraitMonoSpace) != 0;
            }
            CFRelease(Traits);
        }
        if (CFTypeRef const Axes =
                CTFontDescriptorCopyAttribute(Desc, kCTFontVariationAxesAttribute)) {
            Out.VariableFont = true;
            CFRelease(Axes);
        }
        if (CFURLRef const Url = static_cast<CFURLRef>(
                CTFontDescriptorCopyAttribute(Desc, kCTFontURLAttribute))) {
            if (CFStringRef const Path = CFURLCopyFileSystemPath(Url, kCFURLPOSIXPathStyle)) {
                Out.SourcePath = cfToUtf8(Path);
                CFRelease(Path);
            }
            CFRelease(Url);
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IFontProvider> createNativeFontProvider() {
    return std::make_unique<CoreTextFontProvider>();
}

} // namespace infra::platform
