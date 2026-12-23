// WindowsFontProvider.cpp — Windows 系统字体提供者(注册表枚举, 无 DirectWrite 依赖).
//
// 只在本文件出现 Windows 平台头(平台无关性边界):
//   * 枚举: HKLM/HKCU "SOFTWARE\Microsoft\Windows NT\CurrentVersion\Fonts"
//           值名 = 家族/样式, 值 = 文件名(相对 %WINDIR%\Fonts)或完整路径;
//   * 匹配: 家族名大小写不敏感精确匹配 + CSS 字重就近(无精确则系统回退链);
//   * 回退链: 语言前缀 → 随系统字体家族(zh → 雅黑/黑体/宋体, ja → Yu Gothic,
//            ko → Malgun Gothic, 其余 → Segoe UI + 雅黑兜 CJK);
//   * 变更通知: 未监听 WM_FONTCHANGE, revision 恒为 0(前端对账不触发事件);
//   * 样式解析: 值名尾部 "Bold"/"Italic"/"Light"... 词拆分为样式, 家族取余部;
//     集合条目("Microsoft YaHei & Microsoft YaHei UI")取 '&' 前部分.
//
// 与 CoreText 路径的差异(已知限制): 非英文系统注册表值名为本地化显示名,
// 精确家族匹配可能失配 —— 发现路径(枚举 + FreeType 覆盖度打分)不受影响,
// 引擎默认字体选取不依赖家族名.

#include <infra/platform/font/IFontProvider.hpp>

#include <Windows.h>
#include <winreg.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

namespace infra::platform {

namespace {

// ============================ 字符串工具 ===================================

/// @brief UTF-16 → UTF-8.
[[nodiscard]] std::string wideToUtf8(std::wstring_view Text)
{
    if (Text.empty())
    {
        return {};
    }
    int const Size = WideCharToMultiByte(CP_UTF8, 0, Text.data(),
                                         static_cast<int>(Text.size()), nullptr, 0, nullptr, nullptr);
    if (Size <= 0)
    {
        return {};
    }
    std::string Out(static_cast<size_t>(Size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()),
                        Out.data(), Size, nullptr, nullptr);
    return Out;
}

/// @brief ASCII 小写(家族名比较; 非 ASCII 原样保留).
[[nodiscard]] std::string asciiLower(std::string_view Text)
{
    std::string Out(Text);
    std::transform(Out.begin(), Out.end(), Out.begin(),
                   [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
    return Out;
}

/// @brief 忽略大小写的后缀判断.
[[nodiscard]] bool endsWithIgnoreCase(std::string_view Text, std::string_view Suffix)
{
    if (Text.size() < Suffix.size())
    {
        return false;
    }
    for (size_t Offset = 0; Offset < Suffix.size(); ++Offset)
    {
        if (std::tolower(static_cast<unsigned char>(Text[Text.size() - Suffix.size() + Offset])) !=
            std::tolower(static_cast<unsigned char>(Suffix[Offset])))
        {
            return false;
        }
    }
    return true;
}

/// @brief 去掉尾部空白.
void trimRight(std::string& Text)
{
    while (!Text.empty() && Text.back() == ' ')
    {
        Text.pop_back();
    }
}

// ============================ 样式解析 =====================================

/// @brief CSS 数值字重词表(长词在前: "SemiBold" 先于 "Bold" 匹配).
constexpr struct {
    char const* Token;
    uint16_t Weight;
} kWeightTokens[] = {
    {"ExtraLight", 200}, {"UltraLight", 200}, {"SemiLight", 350},
    {"ExtraBold", 800},  {"UltraBold", 800},  {"SemiBold", 600},
    {"DemiBold", 600},   {"Thin", 100},       {"Light", 300},
    {"Regular", 400},    {"Medium", 500},     {"Bold", 700},
    {"Demi", 600},       {"Black", 900},      {"Heavy", 900},
};

/// @brief 等宽字体家族判定(常见随系统等宽家族).
[[nodiscard]] bool isMonospaceFamily(std::string_view Family)
{
    std::string const Lower = asciiLower(Family);
    return Lower.find("consolas") != std::string::npos ||
           Lower.find("courier") != std::string::npos ||
           Lower.find("mono") != std::string::npos ||
           Lower.find("console") != std::string::npos ||
           Lower.find("terminal") != std::string::npos;
}

/**
 * @brief 解析注册表值名 → 家族 / 字重 / 斜体.
 *
 * 例: "Arial Bold (TrueType)" → {Arial, 700, false};
 *     "Microsoft YaHei & Microsoft YaHei UI (TrueType)" → {Microsoft YaHei, 400, false};
 *     "Segoe UI Black Italic (TrueType)" → {Segoe UI, 900, true}.
 */
[[nodiscard]] FontDescriptor parseRegistryName(std::string_view RawName)
{
    FontDescriptor Out;
    std::string Name(RawName);

    // 集合条目: 取 '&' 前的家族部分.
    if (size_t const Amp = Name.find('&'); Amp != std::string::npos)
    {
        Name.erase(Amp);
        trimRight(Name);
    }

    // 尾部注册表格式后缀.
    for (char const* Suffix : {"(TrueType)", "(OpenType)", "(Type 1)", "(All res)"})
    {
        if (endsWithIgnoreCase(Name, Suffix))
        {
            Name.erase(Name.size() - std::strlen(Suffix));
            trimRight(Name);
            break;
        }
    }

    // 样式后缀逐词拆分(先斜体, 再字重; 最多各一次).
    bool AnyItalic = false;
    for (char const* Token : {"Italic", "Oblique"})
    {
        size_t const TokenLength = std::strlen(Token);
        if (Name.size() > TokenLength &&
            Name[Name.size() - TokenLength - 1] == ' ' &&
            endsWithIgnoreCase(Name, Token))
        {
            Name.erase(Name.size() - TokenLength - 1);
            trimRight(Name);
            AnyItalic = true;
            break;
        }
    }
    bool AnyWeight = false;
    for (auto const& [Token, Weight] : kWeightTokens)
    {
        size_t const TokenLength = std::strlen(Token);
        if (Name.size() > TokenLength &&
            Name[Name.size() - TokenLength - 1] == ' ' &&
            endsWithIgnoreCase(Name, Token))
        {
            Name.erase(Name.size() - TokenLength - 1);
            trimRight(Name);
            Out.Weight = Weight;
            AnyWeight = true;
            break;
        }
    }

    Out.Italic = AnyItalic;
    Out.FamilyName = std::move(Name);
    if (Out.FamilyName.empty())
    {
        return {};
    }
    Out.Monospace = isMonospaceFamily(Out.FamilyName);

    // 样式名(显示用): "Bold Italic" / "Light" ...
    std::string Style;
    if (AnyWeight)
    {
        Style = "Bold";   // 占位, 下方按字重精确填
        switch (Out.Weight)
        {
        case 100: Style = "Thin"; break;
        case 200: Style = "ExtraLight"; break;
        case 300: Style = "Light"; break;
        case 350: Style = "SemiLight"; break;
        case 500: Style = "Medium"; break;
        case 600: Style = "SemiBold"; break;
        case 700: Style = "Bold"; break;
        case 800: Style = "ExtraBold"; break;
        case 900: Style = "Black"; break;
        default:  Style = "Regular"; break;
        }
    }
    else
    {
        Style = "Regular";
    }
    if (AnyItalic)
    {
        Style += " Italic";
    }
    Out.StyleName = std::move(Style);
    return Out;
}

// ============================ 注册表枚举 ===================================

/// @brief 字体目录(%WINDIR%\Fonts).
[[nodiscard]] std::wstring windowsFontsDir()
{
    wchar_t Buffer[MAX_PATH]{};
    UINT const Length = GetWindowsDirectoryW(Buffer, MAX_PATH);
    if (Length == 0 || Length >= MAX_PATH)
    {
        return L"C:\\Windows\\Fonts";
    }
    return std::wstring(Buffer) + L"\\Fonts";
}

/// @brief 注册表值数据 → 字体文件绝对路径(不存在返回空).
[[nodiscard]] std::string resolveFontPath(std::wstring_view Data, std::wstring const& FontsDir)
{
    if (Data.empty())
    {
        return {};
    }
    bool const IsAbsolute =
        Data.size() >= 3 && std::iswalpha(Data[0]) && Data[1] == L':' &&
        (Data[2] == L'\\' || Data[2] == L'/');
    std::wstring const Full = IsAbsolute ? std::wstring(Data) : FontsDir + L"\\" + std::wstring(Data);
    DWORD const Attributes = GetFileAttributesW(Full.c_str());
    if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        return {};
    }
    return wideToUtf8(Full);
}

/**
 * @brief 枚举注册表字体键的全部值 → 描述符(按家族名排序, 稳定输出).
 */
[[nodiscard]] std::vector<FontDescriptor> enumerateRegistryFonts()
{
    std::vector<FontDescriptor> Out;
    std::wstring const FontsDir = windowsFontsDir();

    for (HKEY Root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER})
    {
        HKEY Key = nullptr;
        if (RegOpenKeyExW(Root, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts",
                          0, KEY_READ, &Key) != ERROR_SUCCESS)
        {
            continue;
        }
        DWORD ValueCount = 0;
        DWORD MaxNameLength = 0;
        if (RegQueryInfoKeyW(Key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                             &ValueCount, &MaxNameLength, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
        {
            RegCloseKey(Key);
            continue;
        }
        ++MaxNameLength;   // 含结尾 NUL
        std::wstring Name(MaxNameLength, L'\0');
        for (DWORD Index = 0; Index < ValueCount; ++Index)
        {
            DWORD NameLength = MaxNameLength;
            wchar_t Data[1024]{};
            DWORD DataLength = sizeof(Data);
            DWORD Type = 0;
            if (RegEnumValueW(Key, Index, Name.data(), &NameLength, nullptr, &Type,
                              reinterpret_cast<BYTE*>(Data), &DataLength) != ERROR_SUCCESS)
            {
                continue;
            }
            if (Type != REG_SZ && Type != REG_EXPAND_SZ)
            {
                continue;
            }
            size_t DataChars = DataLength / sizeof(wchar_t);
            if (DataChars > 0 && Data[DataChars - 1] == L'\0')
            {
                --DataChars;   // 去掉结尾 NUL
            }
            if (DataChars == 0)
            {
                continue;
            }
            std::string const Path = resolveFontPath(std::wstring_view(Data, DataChars), FontsDir);
            if (Path.empty())
            {
                continue;
            }
            FontDescriptor Descriptor = parseRegistryName(
                wideToUtf8(std::wstring_view(Name.c_str(), NameLength)));
            if (Descriptor.FamilyName.empty())
            {
                continue;
            }
            Descriptor.SourcePath = std::move(Path);
            Out.push_back(std::move(Descriptor));
        }
        RegCloseKey(Key);
    }

    std::stable_sort(Out.begin(), Out.end(), [](FontDescriptor const& L, FontDescriptor const& R) {
        return asciiLower(L.FamilyName) < asciiLower(R.FamilyName);
    });
    return Out;
}

} // namespace

namespace {

class WindowsFontProvider final : public IFontProvider {
public:
    [[nodiscard]] FontProviderCapabilities capabilities() const noexcept override
    {
        FontProviderCapabilities Caps;
        Caps.Enumeration   = true;
        Caps.Matching      = true;
        Caps.FallbackChain = true;
        Caps.VariableFonts = false;   // 注册表无法可靠识别可变字体
        return Caps;
    }

    [[nodiscard]] std::vector<FontDescriptor> enumerateFonts() override
    {
        return enumerateRegistryFonts();
    }

    [[nodiscard]] FontMatchResult matchFont(FontMatchRequest const& Request) override
    {
        std::vector<FontDescriptor> const Fonts = enumerateFonts();
        std::string const Want = asciiLower(Request.FamilyName);

        // ① 家族精确匹配(大小写不敏感): 字重就近, 斜体请求优先斜体.
        FontDescriptor const* Best = nullptr;
        int BestDistance = INT_MAX;
        for (FontDescriptor const& Descriptor : Fonts)
        {
            if (asciiLower(Descriptor.FamilyName) != Want)
            {
                continue;
            }
            int Distance = std::abs(static_cast<int>(Descriptor.Weight) -
                                    static_cast<int>(Request.Weight == 0 ? 400 : Request.Weight));
            if (Request.Italic && !Descriptor.Italic)
            {
                Distance += 1000;
            }
            if (Distance < BestDistance)
            {
                BestDistance = Distance;
                Best = &Descriptor;
            }
        }
        if (Best)
        {
            return {*Best, false};
        }

        // ② 精确失败走系统回退链首项.
        std::vector<FontMatchResult> const Chain = fallbackChain(Request.Language);
        if (!Chain.empty())
        {
            return Chain.front();
        }
        return {};
    }

    [[nodiscard]] std::vector<FontMatchResult> fallbackChain(std::string_view Language) override
    {
        // 语言前缀 → 首选家族(Windows 随系统字体).
        std::vector<std::string_view> Families;
        if (Language.starts_with("zh"))
        {
            Families = {"Microsoft YaHei", "SimHei", "SimSun"};
        }
        else if (Language.starts_with("ja"))
        {
            Families = {"Yu Gothic UI", "Meiryo", "Microsoft YaHei"};
        }
        else if (Language.starts_with("ko"))
        {
            Families = {"Malgun Gothic", "Microsoft YaHei"};
        }
        else
        {
            Families = {"Segoe UI", "Microsoft YaHei"};
        }

        std::vector<FontDescriptor> const Fonts = enumerateFonts();
        std::vector<FontMatchResult> Out;
        for (std::string_view Family : Families)
        {
            FontDescriptor const* Best = nullptr;
            int BestDistance = INT_MAX;
            for (FontDescriptor const& Descriptor : Fonts)
            {
                if (asciiLower(Descriptor.FamilyName) != asciiLower(Family))
                {
                    continue;
                }
                // 常规字重/非斜体优先作为回退.
                int const Distance =
                    std::abs(static_cast<int>(Descriptor.Weight) - 400) +
                    (Descriptor.Italic ? 500 : 0);
                if (Distance < BestDistance)
                {
                    BestDistance = Distance;
                    Best = &Descriptor;
                }
            }
            if (Best)
            {
                Out.push_back({*Best, true});
            }
        }
        return Out;
    }

    /**
     * @brief 字体库版本号: 未监听 WM_FONTCHANGE, 恒为 0(对账退化为不触发
     *        FontDatabaseChanged 事件; 与 Null 占位行为一致).
     */
    [[nodiscard]] uint64_t revision() const noexcept override
    {
        return 0;
    }
};

} // namespace

std::unique_ptr<IFontProvider> createNativeFontProvider()
{
    return std::make_unique<WindowsFontProvider>();
}

} // namespace infra::platform
