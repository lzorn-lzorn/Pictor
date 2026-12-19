// FontTextBackend.cpp — 字体文本后端实现(FreeType + HarfBuzz; 平台头不出本文件).
//
// 移植自 __ui/font_service/FontService.cpp 的低层部分(整形/回退/排版/
// 光栅化), 剥离图集与纹理(交上层); 语义与参考实现一致:
//   * 整形: HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES, 簇为码点索引;
//   * 回退: 主字体缺字形(notdef)时按回退链逐簇替换;
//   * 换行: 段落(换行符/CRLF)内按 Unicode 空白簇安全边界折行, 超长词溢出;
//   * 光栅化: NO_HINTING + COLOR, 灰度/单色 → 白字 RGBA8 覆盖, BGRA 直通;
//   * 固定尺寸字体: 选最近尺寸读取, 度量/位图按 BitmapScale 缩放.

#include <infra/platform/font/FontTextBackend.hpp>

#include <infra/common/Exception.hpp>

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace infra::platform {

namespace {

// ---- 字体句柄分配 ----

std::atomic<uint64_t> NextFontHandle{1};

[[nodiscard]] uint64_t allocateFontHandle() {
    uint64_t Value = NextFontHandle.load(std::memory_order_relaxed);
    for (;;) {
        if (Value == std::numeric_limits<uint64_t>::max()) {
            throwOverFlowException("Font handle space exhausted");
        }
        if (NextFontHandle.compare_exchange_weak(Value, Value + 1, std::memory_order_relaxed)) {
            return Value;
        }
    }
}

// ---- Unicode 校验 ----

void validateUtf32(std::u32string_view Text) {
    for (char32_t Scalar : Text) {
        if (Scalar > 0x10FFFF || (Scalar >= 0xD800 && Scalar <= 0xDFFF)) {
            throwInvalidArgumentException("Invalid Unicode scalar");
        }
    }
}

// ---- 换行空白(Unicode 空白簇安全边界) ----

[[nodiscard]] bool isWrapSpace(uint32_t Value) {
    return Value == ' ' || Value == '\t' || Value == 0x1680 ||
           (Value >= 0x2000 && Value <= 0x2006) ||
           (Value >= 0x2008 && Value <= 0x200A) ||
           Value == 0x205F || Value == 0x3000;
}

} // namespace

// ============================ 整形 ==========================================

namespace {

struct ShapedGlyph {
    hb_glyph_info_t Info;
    hb_glyph_position_t Position;
    uint64_t Font{0};
};

struct ShapedRun {
    std::vector<ShapedGlyph> Glyphs;
    hb_segment_properties_t Properties{};
    float Advance{0};
};

/**
 * @brief 对 [Begin, End) 区间整形; 簇索引平移 Begin 使其为全文码点索引.
 * @note 段属性缺省时按文本推断; 结束后回读实际推断结果.
 */
[[nodiscard]] ShapedRun shape(hb_font_t* Font, std::u32string_view Text,
                              uint32_t Begin, uint32_t End,
                              hb_segment_properties_t const* Properties = nullptr) {
    std::unique_ptr<hb_buffer_t, decltype(&hb_buffer_destroy)> Buffer(hb_buffer_create(),
                                                                     hb_buffer_destroy);
    hb_buffer_set_cluster_level(Buffer.get(), HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
    hb_buffer_set_content_type(Buffer.get(), HB_BUFFER_CONTENT_TYPE_UNICODE);
    for (uint32_t Index = Begin; Index < End; ++Index) {
        hb_buffer_add(Buffer.get(), static_cast<hb_codepoint_t>(Text[Index]), Index - Begin);
    }
    if (Properties) {
        hb_buffer_set_segment_properties(Buffer.get(), Properties);
    } else {
        hb_buffer_guess_segment_properties(Buffer.get());
    }
    hb_shape(Font, Buffer.get(), nullptr, 0);
    if (!hb_buffer_allocation_successful(Buffer.get())) {
        throwRuntimeErrorException("HarfBuzz buffer allocation failed");
    }
    ShapedRun Result;
    hb_buffer_get_segment_properties(Buffer.get(), &Result.Properties);
    unsigned int Count = 0;
    hb_glyph_info_t const* Infos = hb_buffer_get_glyph_infos(Buffer.get(), &Count);
    hb_glyph_position_t const* Positions = hb_buffer_get_glyph_positions(Buffer.get(), nullptr);
    Result.Glyphs.reserve(Count);
    for (unsigned int Index = 0; Index < Count; ++Index) {
        hb_glyph_info_t Info = Infos[Index];
        Info.cluster += Begin;
        Result.Glyphs.push_back({Info, Positions[Index]});
        Result.Advance += static_cast<float>(Positions[Index].x_advance) / 64.0f;
    }
    return Result;
}

} // namespace

// ============================ 内部状态 ======================================

struct FontTextBackend::Impl {
    struct FontRecord {
        FT_Face Face{};
        hb_font_t* Font{};
        std::vector<FontHandle> Fallbacks;
        float BitmapScale{1};
        uint32_t CurrentPixelSize{0};

        /**
         * @brief 设置光栅化/整形像素字号(26.6 固定点); 同字号幂等.
         * 固定尺寸字体选最近可用尺寸并按比例缩放度量.
         */
        void setSize(uint32_t PixelSize) {
            if (PixelSize == CurrentPixelSize) {
                return;
            }
            CurrentPixelSize = PixelSize;
            BitmapScale = 1;
            if (FT_IS_SCALABLE(Face)) {
                if (FT_Set_Char_Size(Face, 0, PixelSize, 72, 72)) {
                    throwRuntimeErrorException("Unable to set font size");
                }
            } else {
                int Best = 0;
                for (int Index = 1; Index < Face->num_fixed_sizes; ++Index) {
                    if (std::abs(static_cast<double>(Face->available_sizes[Index].y_ppem) -
                                 PixelSize) <
                        std::abs(static_cast<double>(Face->available_sizes[Best].y_ppem) -
                                 PixelSize)) {
                        Best = Index;
                    }
                }
                if (FT_Select_Size(Face, Best) || Face->size->metrics.y_ppem == 0) {
                    throwRuntimeErrorException("Unable to select bitmap font size");
                }
                BitmapScale = static_cast<float>(PixelSize) / (64 * Face->size->metrics.y_ppem);
            }
            hb_ft_font_changed(Font);
        }

        ~FontRecord() {
            if (Font) {
                hb_font_destroy(Font);
            }
            if (Face) {
                FT_Done_Face(Face);
            }
        }
    };

    FT_Library Library{};
    std::map<uint64_t, std::unique_ptr<FontRecord>> Fonts;
    std::map<std::string, FontHandle> FontPaths;

    Impl() {
        if (FT_Init_FreeType(&Library)) {
            throwRuntimeErrorException("FreeType initialization failed");
        }
    }

    ~Impl() {
        Fonts.clear();
        FT_Done_FreeType(Library);
    }

    /**
     * @brief 查找字体记录; 未知句柄抛非法参数异常.
     */
    [[nodiscard]] FontRecord* findFont(uint64_t FontValue) {
        auto const Found = Fonts.find(FontValue);
        if (Found == Fonts.end()) {
            throwInvalidArgumentException("Invalid or foreign font handle");
        }
        return Found->second.get();
    }

    /**
     * @brief 整形主字体, 缺字形(notdef)按回退链逐簇替换; 度量按各字体
     *        BitmapScale 修正.
     */
    [[nodiscard]] ShapedRun shapeWithFallback(FontRecord& Record, std::u32string_view Text,
                                              uint32_t Begin, uint32_t End,
                                              hb_segment_properties_t const* Properties = nullptr) {
        ShapedRun Run = shape(Record.Font, Text, Begin, End, Properties);
        if (Record.BitmapScale != 1) {
            Run.Advance = 0;
            for (ShapedGlyph& Glyph : Run.Glyphs) {
                Glyph.Position.x_advance = static_cast<hb_position_t>(
                    std::round(Glyph.Position.x_advance * Record.BitmapScale));
                Glyph.Position.y_advance = static_cast<hb_position_t>(
                    std::round(Glyph.Position.y_advance * Record.BitmapScale));
                Glyph.Position.x_offset = static_cast<hb_position_t>(
                    std::round(Glyph.Position.x_offset * Record.BitmapScale));
                Glyph.Position.y_offset = static_cast<hb_position_t>(
                    std::round(Glyph.Position.y_offset * Record.BitmapScale));
                Run.Advance += static_cast<float>(Glyph.Position.x_advance) / 64.0f;
            }
        }
        if (Record.Fallbacks.empty()) {
            return Run;
        }
        std::set<uint32_t> Boundaries{End};
        for (ShapedGlyph const& Glyph : Run.Glyphs) {
            Boundaries.insert(Glyph.Info.cluster);
        }
        std::vector<ShapedGlyph> Combined;
        for (size_t Index = 0; Index < Run.Glyphs.size();) {
            uint32_t const Cluster = Run.Glyphs[Index].Info.cluster;
            size_t Last = Index + 1;
            while (Last < Run.Glyphs.size() && Run.Glyphs[Last].Info.cluster == Cluster) {
                ++Last;
            }
            bool Replaced = false;
            bool const Missing = std::any_of(Run.Glyphs.begin() + Index, Run.Glyphs.begin() + Last,
                                             [](ShapedGlyph const& Glyph) {
                                                 return Glyph.Info.codepoint == 0;
                                             });
            if (Missing) {
                for (FontHandle Fallback : Record.Fallbacks) {
                    auto const Found = Fonts.find(Fallback.Value);
                    if (Found == Fonts.end()) {
                        continue;
                    }
                    FontRecord& FallbackRecord = *Found->second;
                    ShapedRun Replacement = shape(FallbackRecord.Font, Text, Cluster,
                                                  *Boundaries.upper_bound(Cluster), &Run.Properties);
                    if (Replacement.Glyphs.empty() ||
                        std::any_of(Replacement.Glyphs.begin(), Replacement.Glyphs.end(),
                                    [](ShapedGlyph const& Glyph) {
                                        return Glyph.Info.codepoint == 0;
                                    })) {
                        continue;
                    }
                    float const Ratio = FallbackRecord.BitmapScale;
                    for (ShapedGlyph& Glyph : Replacement.Glyphs) {
                        Glyph.Font = Fallback.Value;
                        Glyph.Position.x_advance = static_cast<hb_position_t>(
                            std::round(Glyph.Position.x_advance * Ratio));
                        Glyph.Position.y_advance = static_cast<hb_position_t>(
                            std::round(Glyph.Position.y_advance * Ratio));
                        Glyph.Position.x_offset = static_cast<hb_position_t>(
                            std::round(Glyph.Position.x_offset * Ratio));
                        Glyph.Position.y_offset = static_cast<hb_position_t>(
                            std::round(Glyph.Position.y_offset * Ratio));
                    }
                    Combined.insert(Combined.end(), Replacement.Glyphs.begin(),
                                    Replacement.Glyphs.end());
                    Replaced = true;
                    break;
                }
            }
            if (!Replaced) {
                Combined.insert(Combined.end(), Run.Glyphs.begin() + Index, Run.Glyphs.begin() + Last);
            }
            Index = Last;
        }
        Run.Glyphs = std::move(Combined);
        Run.Advance = 0;
        for (ShapedGlyph const& Glyph : Run.Glyphs) {
            Run.Advance += static_cast<float>(Glyph.Position.x_advance) / 64.0f;
        }
        return Run;
    }

    /**
     * @brief 把一行整形结果写入排版输出: 字形(笔位/基线/偏移)+ 簇光标 +
     *        行宽高累计(RTL 行从右向左推进, 光标镜像).
     */
    void appendLine(TextLayout& Out, uint64_t Handle, float Scale, ShapedRun const& Run,
                    uint32_t Begin, uint32_t End, float Top) {
        bool const Rtl = HB_DIRECTION_IS_BACKWARD(Run.Properties.direction);
        float const Width = std::abs(Run.Advance) / Scale;
        float PenX = Run.Advance < 0 ? Width : 0.0f;
        float PenY = 0;
        std::map<uint32_t, std::pair<float, float>> Clusters;
        for (ShapedGlyph const& Glyph : Run.Glyphs) {
            float const NextX = PenX + static_cast<float>(Glyph.Position.x_advance) / 64.0f / Scale;
            float const Left = std::min(PenX, NextX);
            float const Right = std::max(PenX, NextX);
            auto const [Found, Inserted] =
                Clusters.emplace(Glyph.Info.cluster, std::make_pair(Left, Right));
            if (!Inserted) {
                Found->second.first = std::min(Found->second.first, Left);
                Found->second.second = std::max(Found->second.second, Right);
            }
            uint64_t const GlyphFont = Glyph.Font == 0 ? Handle : Glyph.Font;
            float const BaselineY = Top + Out.Metrics.Ascent - PenY;
            Out.Glyphs.push_back({GlyphFont, Glyph.Info.codepoint, Glyph.Info.cluster, PenX,
                                  BaselineY, static_cast<float>(Glyph.Position.x_offset) / 64.0f,
                                  static_cast<float>(Glyph.Position.y_offset) / 64.0f});
            PenX = NextX;
            PenY += static_cast<float>(Glyph.Position.y_advance) / 64.0f / Scale;
        }
        auto const AddCaret = [&](uint32_t Offset, float Position) {
            Out.Carets.push_back({Offset, Position, Top, 1.0f / Scale, Out.Metrics.LineHeight});
        };
        if (!Clusters.contains(Begin)) {
            AddCaret(Begin, Rtl ? Width : 0);
        }
        for (auto const& [Cluster, Extent] : Clusters) {
            AddCaret(Cluster, Rtl ? Extent.second : Extent.first);
        }
        if (End != Begin || !Clusters.empty()) {
            AddCaret(End, Rtl ? 0 : Width);
        }
        Out.Metrics.Width = std::max(Out.Metrics.Width, Width);
        Out.Metrics.Height = Top + Out.Metrics.LineHeight;
    }
};

// ============================ 生命周期 ======================================

FontTextBackend::FontTextBackend() : State(std::make_unique<Impl>()) {
}

FontTextBackend::~FontTextBackend() noexcept = default;

// ============================ 字体管理 ======================================

FontHandle FontTextBackend::loadFont(std::string_view Path) {
    if (Path.empty() || Path.find('\0') != std::string_view::npos) {
        throwInvalidArgumentException("Invalid font path");
    }
    std::string const Key(Path);
    if (auto const Found = State->FontPaths.find(Key); Found != State->FontPaths.end()) {
        return Found->second;
    }
    auto Record = std::make_unique<Impl::FontRecord>();
    if (FT_New_Face(State->Library, Key.c_str(), 0, &Record->Face)) {
        throwRuntimeErrorException(std::source_location::current(), "Unable to load font: {}", Key);
    }
    if ((!FT_IS_SCALABLE(Record->Face) && !FT_HAS_FIXED_SIZES(Record->Face)) ||
        FT_Select_Charmap(Record->Face, FT_ENCODING_UNICODE)) {
        throwRuntimeErrorException("A scalable or fixed-size Unicode font is required");
    }
    Record->Font = hb_ft_font_create_referenced(Record->Face);
    if (!Record->Font || Record->Font == hb_font_get_empty()) {
        throwRuntimeErrorException("Unable to create HarfBuzz font");
    }
    hb_ft_font_set_load_flags(Record->Font, FT_LOAD_NO_HINTING | FT_LOAD_COLOR);
    uint64_t const Handle = allocateFontHandle();
    State->Fonts.emplace(Handle, std::move(Record));
    try {
        State->FontPaths.emplace(Key, FontHandle{Handle});
    } catch (...) {
        State->Fonts.erase(Handle);
        throw;
    }
    return FontHandle{Handle};
}

void FontTextBackend::setFallbackFonts(FontHandle Font, std::vector<FontHandle> Fallbacks) {
    Impl::FontRecord* Primary = State->findFont(Font.Value);
    for (FontHandle Fallback : Fallbacks) {
        if (Fallback == Font || !State->Fonts.contains(Fallback.Value)) {
            throwInvalidArgumentException("Invalid fallback font handle");
        }
    }
    Primary->Fallbacks = std::move(Fallbacks);
}

// ============================ 排版 ==========================================

TextLayout FontTextBackend::layoutText(FontHandle Font, std::u32string_view Text, float Size,
                                       float PixelScale, float MaxWidth) {
    Impl::FontRecord* Record = State->findFont(Font.Value);
    double const Pixels = static_cast<double>(Size) * PixelScale;
    if (!std::isfinite(Size) || Size <= 0 || Size > 256 || !std::isfinite(PixelScale) ||
        PixelScale <= 0 || !std::isfinite(Pixels) || Pixels > 512 || !std::isfinite(MaxWidth) ||
        MaxWidth < 0) {
        throwInvalidArgumentException("Invalid text size, scale or wrap width");
    }
    uint32_t const PixelSize =
        static_cast<uint32_t>(std::max(1.0, std::round(Pixels * 64)));
    if (Text.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        throwInvalidArgumentException("Text exceeds HarfBuzz length limits");
    }
    validateUtf32(Text);

    Record->setSize(PixelSize);
    for (FontHandle Fallback : Record->Fallbacks) {
        auto const Found = State->Fonts.find(Fallback.Value);
        if (Found != State->Fonts.end()) {
            Found->second->setSize(PixelSize);
        }
    }

    TextLayout Out;
    Out.PixelSize = PixelSize;
    // 度量: 主字体 + 回退的最大包围(不含斜体/变音符墨迹外伸).
    Out.Metrics.Ascent =
        static_cast<float>(Record->Face->size->metrics.ascender) * Record->BitmapScale / 64.0f / PixelScale;
    Out.Metrics.Descent =
        -static_cast<float>(Record->Face->size->metrics.descender) * Record->BitmapScale / 64.0f / PixelScale;
    Out.Metrics.LineHeight = std::max(
        Out.Metrics.Ascent + Out.Metrics.Descent,
        static_cast<float>(Record->Face->size->metrics.height) * Record->BitmapScale / 64.0f / PixelScale);
    for (FontHandle Fallback : Record->Fallbacks) {
        auto const Found = State->Fonts.find(Fallback.Value);
        if (Found == State->Fonts.end()) {
            continue;
        }
        Impl::FontRecord& Face = *Found->second;
        Out.Metrics.Ascent = std::max(Out.Metrics.Ascent,
            static_cast<float>(Face.Face->size->metrics.ascender) * Face.BitmapScale / 64.0f / PixelScale);
        Out.Metrics.Descent = std::max(Out.Metrics.Descent,
            -static_cast<float>(Face.Face->size->metrics.descender) * Face.BitmapScale / 64.0f / PixelScale);
        Out.Metrics.LineHeight = std::max(Out.Metrics.LineHeight,
            static_cast<float>(Face.Face->size->metrics.height) * Face.BitmapScale / 64.0f / PixelScale);
    }
    Out.Metrics.LineHeight = std::max(Out.Metrics.LineHeight, Out.Metrics.Ascent + Out.Metrics.Descent);
    if (!std::isfinite(Out.Metrics.LineHeight) || !std::isfinite(1.0f / PixelScale)) {
        throwInvalidArgumentException("Scale produces unrepresentable logical metrics");
    }

    // 段落: 换行符/CRLF 切分(每段单方向推断).
    std::vector<std::pair<uint32_t, uint32_t>> Paragraphs;
    uint32_t Begin = 0;
    for (uint32_t Index = 0; Index < Text.size(); ++Index) {
        uint32_t const Point = Text[Index];
        if (Point == U'\n' || Point == U'\r') {
            Paragraphs.emplace_back(Begin, Index);
            Begin = Index + 1;
            if (Point == U'\r' && Index + 1 < Text.size() && Text[Index + 1] == U'\n') {
                Begin = ++Index + 1;
            }
        }
    }
    Paragraphs.emplace_back(Begin, static_cast<uint32_t>(Text.size()));

    for (auto const& [ParagraphBegin, ParagraphEnd] : Paragraphs) {
        ShapedRun const Paragraph = State->shapeWithFallback(*Record, Text, ParagraphBegin, ParagraphEnd);
        std::vector<uint32_t> Breaks;
        if (MaxWidth > 0) {
            std::set<uint32_t> ClusterBoundaries;
            for (ShapedGlyph const& Glyph : Paragraph.Glyphs) {
                ClusterBoundaries.insert(Glyph.Info.cluster);
            }
            for (uint32_t Index = ParagraphBegin; Index + 1 < ParagraphEnd; ++Index) {
                if (isWrapSpace(Text[Index]) && ClusterBoundaries.contains(Index + 1)) {
                    Breaks.push_back(Index + 1);
                }
            }
        }
        Breaks.push_back(ParagraphEnd);
        uint32_t LineBegin = ParagraphBegin;
        size_t BreakIndex = 0;
        do {
            uint32_t LineEnd = Breaks[BreakIndex];
            ShapedRun Line = State->shapeWithFallback(*Record, Text, LineBegin, LineEnd, &Paragraph.Properties);
            size_t ChosenIndex = BreakIndex;
            while (ChosenIndex + 1 < Breaks.size() && std::abs(Line.Advance) / PixelScale <= MaxWidth) {
                uint32_t const CandidateEnd = Breaks[ChosenIndex + 1];
                ShapedRun Candidate =
                    State->shapeWithFallback(*Record, Text, LineBegin, CandidateEnd, &Paragraph.Properties);
                if (std::abs(Candidate.Advance) / PixelScale > MaxWidth) {
                    break;
                }
                Line = std::move(Candidate);
                LineEnd = CandidateEnd;
                ++ChosenIndex;
            }
            State->appendLine(Out, Font.Value, PixelScale, Line, LineBegin, LineEnd,
                              Out.Metrics.Height);
            LineBegin = LineEnd;
            BreakIndex = ChosenIndex + 1;
        } while (LineBegin < ParagraphEnd);
    }

    if (!std::isfinite(Out.Metrics.Width) || !std::isfinite(Out.Metrics.Height)) {
        throwInvalidArgumentException("Text produces unrepresentable logical metrics");
    }
    return Out;
}

// ============================ 光栅化 ========================================

GlyphBitmap FontTextBackend::rasterizeGlyph(uint64_t FontValue, uint32_t GlyphId,
                                            uint32_t PixelSize) {
    Impl::FontRecord* Record = State->findFont(FontValue);
    Record->setSize(PixelSize);
    FT_Face Face = Record->Face;
    if (FT_Load_Glyph(Face, GlyphId, FT_LOAD_NO_HINTING | FT_LOAD_COLOR) ||
        (Face->glyph->format != FT_GLYPH_FORMAT_BITMAP &&
         FT_Render_Glyph(Face->glyph, FT_RENDER_MODE_NORMAL))) {
        throwRuntimeErrorException("FreeType glyph rasterization failed");
    }
    FT_Bitmap const& Bitmap = Face->glyph->bitmap;
    GlyphBitmap Result;
    Result.BearingX = static_cast<int32_t>(std::lround(Face->glyph->bitmap_left * Record->BitmapScale));
    Result.BearingY = static_cast<int32_t>(std::lround(Face->glyph->bitmap_top * Record->BitmapScale));
    uint32_t const Width = static_cast<uint32_t>(
        std::max(1.0f, std::round(Bitmap.width * Record->BitmapScale)));
    uint32_t const Height = static_cast<uint32_t>(
        std::max(1.0f, std::round(Bitmap.rows * Record->BitmapScale)));
    if (!Bitmap.width || !Bitmap.rows) {
        Result.Width = Result.Height = 0;
        return Result;   // 空字形(空格等): 无位图
    }
    Result.Colored = Bitmap.pixel_mode == FT_PIXEL_MODE_BGRA;
    if (Bitmap.pixel_mode != FT_PIXEL_MODE_GRAY && Bitmap.pixel_mode != FT_PIXEL_MODE_MONO &&
        !Result.Colored) {
        throwRuntimeErrorException("Unsupported FreeType bitmap format");
    }
    Result.Width = Width;
    Result.Height = Height;
    Result.Pixels.resize(static_cast<size_t>(Width) * Height * 4);
    for (uint32_t Row = 0; Row < Height; ++Row) {
        int64_t const Pitch = static_cast<int64_t>(Bitmap.pitch);
        uint32_t const SampleRow =
            static_cast<uint32_t>(static_cast<uint64_t>(Row) * Bitmap.rows / Height);
        uint32_t const SourceRow = Pitch < 0 ? Bitmap.rows - SampleRow - 1 : SampleRow;
        uint8_t const* Source = Bitmap.buffer + SourceRow * std::abs(Pitch);
        for (uint32_t Column = 0; Column < Width; ++Column) {
            uint32_t const SampleColumn = static_cast<uint32_t>(
                static_cast<uint64_t>(Column) * Bitmap.width / Width);
            size_t const Pixel = (static_cast<size_t>(Row) * Width + Column) * 4;
            if (Result.Colored) {
                uint8_t const* ColorPixel = Source + SampleColumn * 4;
                unsigned int const Alpha = ColorPixel[3];
                for (size_t Channel = 0; Channel < 3; ++Channel) {
                    Result.Pixels[Pixel + Channel] = static_cast<uint8_t>(
                        Alpha == 0 ? 0
                                   : std::min(255u, (ColorPixel[2 - Channel] * 255u + Alpha / 2) / Alpha));
                }
                Result.Pixels[Pixel + 3] = static_cast<uint8_t>(Alpha);
                continue;
            }
            unsigned int Coverage = 0;
            if (Bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
                Coverage = (Source[SampleColumn / 8] & (0x80 >> (SampleColumn % 8))) ? 255 : 0;
            } else {
                if (Bitmap.num_grays < 2) {
                    throwRuntimeErrorException("Invalid grayscale bitmap");
                }
                Coverage = std::min(255u, static_cast<unsigned int>(Source[SampleColumn]) * 255u /
                                              (Bitmap.num_grays - 1u));
            }
            Result.Pixels[Pixel] = Result.Pixels[Pixel + 1] = Result.Pixels[Pixel + 2] = 0xFF;
            Result.Pixels[Pixel + 3] = static_cast<uint8_t>(Coverage);
        }
    }
    return Result;
}

} // namespace infra::platform
