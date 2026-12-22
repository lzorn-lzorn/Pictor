// FontService.cpp — 文本服务实现: 字形光栅化缓存 + 图集页安置 + 纹理上传.
//
// 分工: 整形/换行/度量/光栅化在 infra/platform/font FontTextBackend;
// 本文件只做 UI 侧工作 —— 按 (字体, 字形, 像素字号) 缓存光栅结果, 以
// 1024² 页 + 货架(shelf)安置打包进 RGBA8 图集, 经 IUIRenderer 立即上传.

#include <caelum/FontService.hpp>

#include <caelum/Error.hpp>
#include <caelum/TextLayoutEngine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <tuple>
#include <utility>

namespace caelum::ui {

namespace {

constexpr uint32_t AtlasSize = 1024;

} // namespace

struct FontService::Impl
{
    infra::platform::FontTextBackend Backend;
    IUIRenderer& Renderer;

    struct Page
    {
        TextureHandle Texture;
        std::vector<uint8_t> Pixels;
        uint32_t NextX{1}, NextY{1}, ShelfHeight{0};
    };

    struct CachedGlyph
    {
        TextureHandle Texture;
        Rect UV;
        float Left{0}, Top{0}, Width{0}, Height{0};
        bool Colored{false};
    };

    std::vector<Page> Pages;
    std::map<std::tuple<uint64_t, uint32_t, uint32_t>, CachedGlyph> Cache;

    explicit Impl(IUIRenderer& RendererValue) : Renderer(RendererValue)
    {
    }

    ~Impl() noexcept
    {
        for (Page const& PageValue : Pages)
        {
            try
            {
                Renderer.destroyTexture(PageValue.Texture);
            }
            catch (...)
            {
                // 渲染器故障时尽力回收其余图集(与参考实现一致).
            }
        }
    }

    /**
     * @brief 光栅化 + 缓存 + 图集安置; 每字形 2 像素隔离边(线性采样安全).
     * 空字形(空格等)返回零尺寸缓存项.
     */
    CachedGlyph rasterize(uint64_t FontValue, uint32_t GlyphId, uint32_t PixelSize)
    {
        auto const Key = std::make_tuple(FontValue, GlyphId, PixelSize);
        if (auto const Found = Cache.find(Key); Found != Cache.end())
        {
            return Found->second;
        }
        infra::platform::GlyphBitmap const Bitmap =
            Backend.rasterizeGlyph(FontValue, GlyphId, PixelSize);
        CachedGlyph Glyph;
        Glyph.Left = static_cast<float>(Bitmap.BearingX);
        Glyph.Top = static_cast<float>(Bitmap.BearingY);
        Glyph.Width = static_cast<float>(Bitmap.Width);
        Glyph.Height = static_cast<float>(Bitmap.Height);
        Glyph.Colored = Bitmap.Colored;
        if (!Bitmap.Width || !Bitmap.Height)
        {
            Cache.emplace(Key, Glyph);
            return Glyph;
        }

        // 1 像素边距 patch(参考实现: 2 像素隔离, 采样取 +1 起始).
        uint32_t const PatchWidth = Bitmap.Width + 2;
        uint32_t const PatchHeight = Bitmap.Height + 2;
        if (PatchWidth > AtlasSize - 2 || PatchHeight > AtlasSize - 2)
        {
            throwRuntimeError("Glyph exceeds atlas page size");
        }
        std::vector<uint8_t> Patch(static_cast<size_t>(PatchWidth) * PatchHeight * 4);
        for (uint32_t Row = 0; Row < Bitmap.Height; ++Row)
        {
            std::copy_n(Bitmap.Pixels.begin() + static_cast<ptrdiff_t>(Row) * Bitmap.Width * 4,
                        Bitmap.Width * 4,
                        Patch.begin() + static_cast<ptrdiff_t>(Row + 1) * PatchWidth * 4 + 4);
        }

        // 货架安置: 现有页放不下则开新页(整页空白, 创建时上传).
        Page* Target = nullptr;
        uint32_t TargetX = 0, TargetY = 0;
        for (Page& PageValue : Pages)
        {
            uint32_t NextX = PageValue.NextX;
            uint32_t NextY = PageValue.NextY;
            if (NextX + PatchWidth > AtlasSize)
            {
                NextX = 1;
                NextY += PageValue.ShelfHeight;
            }
            if (NextY + PatchHeight <= AtlasSize)
            {
                Target = &PageValue;
                TargetX = NextX;
                TargetY = NextY;
                break;
            }
        }
        if (!Target)
        {
            Page NewPage;
            NewPage.Pixels.resize(static_cast<size_t>(AtlasSize) * AtlasSize * 4);
            NewPage.Texture =
                Renderer.createTexture({AtlasSize, AtlasSize, std::span<uint8_t const>(NewPage.Pixels)});
            if (!NewPage.Texture.Value)
            {
                throwRuntimeError("Renderer returned invalid atlas handle");
            }
            Pages.push_back(std::move(NewPage));
            Target = &Pages.back();
            TargetX = TargetY = 1;
        }
        Renderer.updateTexture(Target->Texture,
                               {TargetX, TargetY, PatchWidth, PatchHeight,
                                std::span<uint8_t const>(Patch)});
        // CPU 镜像(整页重传时的依据; 与参考实现一致).
        for (uint32_t Row = 0; Row < PatchHeight; ++Row)
        {
            auto const Source = Patch.begin() + static_cast<ptrdiff_t>(Row) * PatchWidth * 4;
            auto const Destination = Target->Pixels.begin() +
                static_cast<ptrdiff_t>(static_cast<size_t>(TargetY + Row) * AtlasSize + TargetX) * 4;
            std::copy_n(Source, PatchWidth * 4, Destination);
        }
        if (TargetY != Target->NextY)
        {
            Target->ShelfHeight = 0;
        }
        Target->NextX = TargetX + PatchWidth;
        Target->NextY = TargetY;
        Target->ShelfHeight = std::max(Target->ShelfHeight, PatchHeight);
        Glyph.Texture = Target->Texture;
        float const AW = static_cast<float>(AtlasSize);
        Glyph.UV = {static_cast<float>(TargetX + 1) / AW, static_cast<float>(TargetY + 1) / AW,
                    static_cast<float>(Bitmap.Width) / AW, static_cast<float>(Bitmap.Height) / AW};
        Cache.emplace(Key, Glyph);
        return Glyph;
    }
};

FontService& FontService::self()
{
    static FontService Instance;
    return Instance;
}

FontService::~FontService() noexcept = default;

void FontService::initialize(IUIRenderer& Renderer)
{
    if (State)
    {
        if (&State->Renderer != &Renderer)
        {
            throwLogicError("Text service is bound to a different renderer");
        }
        return;
    }
    State = std::make_unique<Impl>(Renderer);
}

bool FontService::isInitialized() const noexcept
{
    return State != nullptr;
}

void FontService::shutdown() noexcept
{
    State.reset();
}

void FontService::invalidateAtlases()
{
    checkInitialized();
    // 评审 P1-4: 销毁全部图集纹理并清空字形缓存 —— 字体句柄/回退链
    // 保留(句柄属于低层 FontTextBackend, 不随图集失效); 后续排版调用
    // 自动重新光栅化并上传.
    for (Impl::Page& PageValue : State->Pages)
    {
        if (PageValue.Texture.Value)
        {
            State->Renderer.destroyTexture(PageValue.Texture);
        }
    }
    State->Pages.clear();
    State->Cache.clear();
}

void FontService::checkInitialized() const
{
    if (!isInitialized())
    {
        throwLogicError("Text service is not initialized");
    }
}

FontHandle FontService::loadFont(std::string const& Path)
{
    checkInitialized();
    if (Path.empty() || Path.find('\0') != std::string::npos)
    {
        throwInvalidArgument("Invalid font path");
    }
    return State->Backend.loadFont(Path);
}

void FontService::setFallbackFonts(FontHandle Font, std::vector<FontHandle> Fallbacks)
{
    checkInitialized();
    State->Backend.setFallbackFonts(Font, std::move(Fallbacks));
}

TextLayout FontService::createTextLayout(FontHandle Font, std::u32string_view UTF32, float Size,
                                         float PixelScale, float MaxWidth)
{
    checkInitialized();
    if (Font.Value == 0)
    {
        throwInvalidArgument("Invalid or foreign font handle");
    }
    infra::platform::TextLayout const Shaped =
        State->Backend.layoutText(Font, UTF32, Size, PixelScale, MaxWidth);

    TextLayout Out;
    Out.Metrics = {Shaped.Metrics.Width, Shaped.Metrics.Height, Shaped.Metrics.Ascent,
                   Shaped.Metrics.Descent, Shaped.Metrics.LineHeight};
    for (infra::platform::PositionedGlyph const& Positioned : Shaped.Glyphs)
    {
        Impl::CachedGlyph const Bitmap = State->rasterize(Positioned.Font, Positioned.GlyphId,
                                                          Shaped.PixelSize);
        if (Bitmap.Width <= 0 || Bitmap.Height <= 0)
        {
            continue;
        }
        TextGlyph Glyph;
        Glyph.Texture = Bitmap.Texture;
        Glyph.Bounds = {Positioned.PenX + (Positioned.OffsetX + Bitmap.Left) / PixelScale,
                        Positioned.BaselineY - (Positioned.OffsetY + Bitmap.Top) / PixelScale,
                        Bitmap.Width / PixelScale, Bitmap.Height / PixelScale};
        Glyph.UV = Bitmap.UV;
        Glyph.Cluster = Positioned.Cluster;
        Glyph.Colored = Bitmap.Colored;
        Out.Glyphs.push_back(Glyph);
    }
    for (infra::platform::TextCaret const& Caret : Shaped.Carets)
    {
        Out.Carets.push_back({Caret.Offset, {Caret.X, Caret.Y, Caret.Width, Caret.Height}});
    }
    return Out;
}

void FontService::setDefaultFont(FontHandle Value) noexcept
{
    DefaultFont = Value;
}

FontHandle FontService::defaultFont() const noexcept
{
    return DefaultFont;
}

void FontService::setDefaultFallbackFonts(std::vector<FontHandle> Value)
{
    DefaultFallbacks = std::move(Value);
}

std::vector<FontHandle> const& FontService::defaultFallbackFonts() const noexcept
{
    return DefaultFallbacks;
}

std::unique_ptr<TextLayoutEngine> FontService::createTextLayoutEngine()
{
    return std::unique_ptr<TextLayoutEngine>(
        new TextLayoutEngine(DefaultFont, DefaultFallbacks));
}

} // namespace caelum::ui
