// SystemFontDiscovery.cpp — 系统字体路径发现实现(枚举 + 覆盖度打分).
//
// 移植自 __ui/font_service/SystemFonts.cpp 的发现逻辑: 平台枚举经
// IFontProvider(本文件零平台头), 逐路径 FreeType 探测评分 —— 临时
// FT_Library 只做探测, 不污染 FontTextBackend 的字体表.

#include <infra/platform/font/SystemFontDiscovery.hpp>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

namespace infra::platform {

SystemFontSet discoverSystemFontPaths(IFontProvider& Provider)
{
    SystemFontSet Result;

    // ① 平台枚举 → 去重路径集合(级联表无路径, 必须走枚举).
    std::vector<FontDescriptor> const Descriptors = Provider.enumerateFonts();
    std::set<std::string> Paths;
    for (FontDescriptor const& Descriptor : Descriptors)
    {
        if (!Descriptor.SourcePath.empty())
        {
            Paths.insert(Descriptor.SourcePath);
        }
    }
    if (Paths.empty())
    {
        return Result;
    }

    // ② 逐路径探测(临时库; 与 __ui 相同).
    FT_Library Library = nullptr;
    if (FT_Init_FreeType(&Library))
    {
        return Result;
    }
    std::unique_ptr<std::remove_pointer_t<FT_Library>, decltype(&FT_Done_FreeType)> const
        OwnedLibrary(Library, FT_Done_FreeType);

    struct Candidate
    {
        std::string Path;
        int Score{0};
    };
    std::vector<Candidate> TextFonts;
    for (std::string const& Path : Paths)
    {
        FT_Face Face = nullptr;
        if (FT_New_Face(Library, Path.c_str(), 0, &Face))
        {
            continue;
        }
        std::unique_ptr<std::remove_pointer_t<FT_Face>, decltype(&FT_Done_Face)> const
            OwnedFace(Face, FT_Done_Face);
        if (FT_Select_Charmap(Face, FT_ENCODING_UNICODE))
        {
            continue;
        }
        if (FT_HAS_COLOR(Face) && FT_Get_Char_Index(Face, 0x1F600))
        {
            Result.EmojiFontPaths.push_back(Path);
        }
        else if (FT_IS_SCALABLE(Face) && FT_Get_Char_Index(Face, 'A'))
        {
            int Score = 0;
            for (uint32_t const Scalar : {0x4E2Du, 0x4F60u, 0x6C3Cu, 0x20ACu})
            {
                if (FT_Get_Char_Index(Face, Scalar))
                {
                    ++Score;
                }
            }
            if (!(Face->style_flags & (FT_STYLE_FLAG_BOLD | FT_STYLE_FLAG_ITALIC)))
            {
                ++Score;   // 常规字重/样式优先(正文默认)
            }
            TextFonts.push_back({Path, Score});
        }
    }
    std::stable_sort(TextFonts.begin(), TextFonts.end(),
                     [](Candidate const& L, Candidate const& R) { return L.Score > R.Score; });
    for (Candidate const& Font : TextFonts)
    {
        if (Result.TextFontPaths.size() == 4)
        {
            break;
        }
        Result.TextFontPaths.push_back(Font.Path);
    }
    if (Result.EmojiFontPaths.size() > 2)
    {
        Result.EmojiFontPaths.resize(2);
    }
    return Result;
}

} // namespace infra::platform
