#include <caelum/widgets/ImageWidget.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/widgets/ImageAsset.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

namespace {
// Repeat 填充单帧平铺上限(评审 P1-3): 1×1 纹理 + 大控件不再产生百万级
// 顶点尖峰; 超限部分静默截断(降级不崩溃, 与加载器语义一致).
constexpr size_t MaxRepeatTilesPerFrame = 4096;

// 白像素透明阈值(0..255 通道).
constexpr uint8_t WhiteThreshold = 250;

// 九宫格区块索引(源矩形 UV, 目标矩形按同构切分).
constexpr float SliceEpsilon = 1e-4f;

// 白像素透明化(幂等; 共享图片先复制再改 —— 不污染其他使用者的像素).
void applyWhiteTransparent(std::shared_ptr<Image>& Source)
{
    if (!Source)
    {
        return;
    }
    if (Source.use_count() > 1)
    {
        Source = std::make_shared<Image>(*Source);   // copy-on-write
    }
    std::span<uint8_t> Pixels = Source->pixels();
    for (size_t I = 0; I + 3 < Pixels.size(); I += 4)
    {
        if (Pixels[I] >= WhiteThreshold && Pixels[I + 1] >= WhiteThreshold &&
            Pixels[I + 2] >= WhiteThreshold)
        {
            Pixels[I + 3] = 0;
        }
    }
}
} // namespace

ImageWidget::ImageWidget(std::shared_ptr<Image> Source) : Source(std::move(Source)) {}

ImageWidget::~ImageWidget()
{
    // 评审 P1-2: 释放 GPU 纹理与后端槽位. 引擎生命周期保证控件树先于
    // 渲染后端析构(UISubsystem::onShutdown 先 Root.reset 再 Backend 释放),
    // 此处 UploadedRenderer 悬空风险由该顺序兜底.
    if (UploadedTexture.Value && UploadedRenderer)
    {
        UploadedRenderer->destroyTexture(UploadedTexture);
    }
}

void ImageWidget::setImage(std::shared_ptr<Image> Source)
{
    if (this->Source == Source)
    {
        return;
    }
    // 换图: 旧纹理随旧图失效, 立即销毁并全量重建(评审 P1-2 换图泄漏).
    if (UploadedTexture.Value && UploadedRenderer)
    {
        UploadedRenderer->destroyTexture(UploadedTexture);
    }
    UploadedTexture = {};
    UploadedRenderer = nullptr;
    UploadedVersion = 0;
    this->Source = std::move(Source);
    SourceLoadTried = true;
    if (WhiteTransparent)
    {
        applyWhiteTransparent(this->Source);   // copy-on-write, 幂等
    }
    invalidateImage();
}

void ImageWidget::setSource(std::string Value)
{
    if (SourcePath == Value)
    {
        return;
    }
    SourcePath = std::move(Value);
    SourceLoadTried = false;
    invalidateImage();
}

void ImageWidget::invalidateTexture()
{
    if (UploadedTexture.Value && UploadedRenderer)
    {
        UploadedRenderer->destroyTexture(UploadedTexture);
    }
    UploadedTexture = {};
    UploadedRenderer = nullptr;
    UploadedVersion = 0;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setSize(Vec2f Value)
{
    if (ExplicitSize == Value)
    {
        return;
    }
    ExplicitSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

void ImageWidget::clearSize() noexcept
{
    if (ExplicitSize == Vec2f{})
    {
        return;
    }
    ExplicitSize = {};
    invalidate(EInvalidationReason::IVisual);
}

void ImageWidget::setPosition(Vec2f Value)
{
    if (ContentOffset == Value)
    {
        return;
    }
    ContentOffset = Value;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setFitMode(EImageFitMode Mode)
{
    if (FitMode == Mode)
    {
        return;
    }
    FitMode = Mode;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setFitAnchor(Vec2f Value)
{
    Vec2f Clamped{std::clamp(Value.x(), 0.0f, 1.0f), std::clamp(Value.y(), 0.0f, 1.0f)};
    if (FitAnchor == Clamped)
    {
        return;
    }
    FitAnchor = Clamped;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setTint(Color Value) noexcept
{
    if (Tint == Value)
    {
        return;
    }
    Tint = Value;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setWhiteTransparent(bool Value)
{
    if (WhiteTransparent == Value)
    {
        return;
    }
    WhiteTransparent = Value;
    if (Source && Value)
    {
        applyWhiteTransparent(Source);   // copy-on-write, 幂等
    }
    // 关闭时无法还原原 alpha(源未保留): 重新加载或由调用方重设图片.
    if (!Value && !SourcePath.empty())
    {
        SourceLoadTried = false;
    }
    invalidateImage();
}

void ImageWidget::setNineSlice(NineSliceInsets Value)
{
    if (NineSlice.Left == Value.Left && NineSlice.Top == Value.Top &&
        NineSlice.Right == Value.Right && NineSlice.Bottom == Value.Bottom)
    {
        return;
    }
    NineSlice = Value;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setSourceUV(Rect UV)
{
    if (SourceUV == UV)
    {
        return;
    }
    SourceUV = UV;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setClipToBounds(bool Value) noexcept
{
    if (ClipToBounds == Value)
    {
        return;
    }
    ClipToBounds = Value;
    invalidate(EInvalidationReason::Clipping);
}

void ImageWidget::invalidateImage()
{
    // 评审 P1-1: 版本对齐清零 → 下一帧经 Image::version() 探测到差异并重传
    // (此前只清 UploadedTexture 不清 UploadedVersion, 依赖 setImage 先递增
    // SourceVersion 的巧合, 不变式无保护; 且原地改图不通知 → 永不重传).
    UploadedVersion = 0;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void ImageWidget::ensureLoaded() const
{
    if (SourceLoadTried || SourcePath.empty())
    {
        return;
    }
    SourceLoadTried = true;
    auto Loaded = loadImageAsset(SourcePath);
    if (!Loaded)
    {
        return;
    }
    if (WhiteTransparent)
    {
        applyWhiteTransparent(Loaded);
    }
    Source = std::move(Loaded);
}

Vec2f ImageWidget::onMeasure(MeasureConstraints) const
{
    if (ExplicitSize.x() > 0 && ExplicitSize.y() > 0)
    {
        return ExplicitSize;
    }
    ensureLoaded();
    if (!Source || Source->isEmpty())
    {
        return {};
    }
    // 原生分辨率: 1 纹素 = 1 设备像素 → 自动尺寸(逻辑点) = 像素尺寸 / DpiScale.
    const float Dpi = effectiveDpiScale() > 0.0f ? effectiveDpiScale() : 1.0f;
    return {static_cast<float>(Source->width()) / Dpi,
            static_cast<float>(Source->height()) / Dpi};
}

Rect ImageWidget::computeContentRect(Vec2f BoundsSize, Vec2f ImageSize) const
{
    Rect Out{0, 0, ImageSize.x(), ImageSize.y()};
    switch (FitMode)
    {
        case EImageFitMode::Stretch:
            Out = {0, 0, BoundsSize.x(), BoundsSize.y()};
            break;
        case EImageFitMode::None:
            break;
        case EImageFitMode::Contain: {
            if (ImageSize.x() <= 0 || ImageSize.y() <= 0)
            {
                break;
            }
            float const Scale = std::min(BoundsSize.x() / ImageSize.x(), BoundsSize.y() / ImageSize.y());
            Out = {0, 0, ImageSize.x() * Scale, ImageSize.y() * Scale};
            break;
        }
        case EImageFitMode::Cover: {
            if (ImageSize.x() <= 0 || ImageSize.y() <= 0)
            {
                break;
            }
            float const Scale = std::max(BoundsSize.x() / ImageSize.x(), BoundsSize.y() / ImageSize.y());
            Out = {0, 0, ImageSize.x() * Scale, ImageSize.y() * Scale};
            break;
        }
        case EImageFitMode::Repeat:
            Out = {0, 0, ImageSize.x(), ImageSize.y()};
            break;
    }
    // 按锚点对齐(缩放后尺寸与控件尺寸的差值 × 锚点).
    Out.X = (BoundsSize.x() - Out.W) * FitAnchor.x();
    Out.Y = (BoundsSize.y() - Out.H) * FitAnchor.y();
    return Out;
}

void ImageWidget::paintNineSlice(PaintContext& Context, TextureHandle Texture, Vec2f BoundsSize,
                                 Vec2f ImageSize) const
{
    float const L = std::min(NineSlice.Left, ImageSize.x());
    float const T = std::min(NineSlice.Top, ImageSize.y());
    float const R = std::min(NineSlice.Right, ImageSize.x() - L);
    float const B = std::min(NineSlice.Bottom, ImageSize.y() - T);
    float const DstL = std::min(NineSlice.Left, BoundsSize.x());
    float const DstT = std::min(NineSlice.Top, BoundsSize.y());
    float const DstR = std::min(NineSlice.Right, BoundsSize.x() - DstL);
    float const DstB = std::min(NineSlice.Bottom, BoundsSize.y() - DstT);
    if (L <= SliceEpsilon && T <= SliceEpsilon && R <= SliceEpsilon && B <= SliceEpsilon)
    {
        // 全 0 = 不启用, 走普通绘制.
        Context.drawImage(Texture, {0, 0, BoundsSize.x(), BoundsSize.y()}, SourceUV, Tint);
        return;
    }
    // 源区块(sx0,sy0)-(sx1,sy1) 与目标区块(dx0,dy0)-(dx1,dy1) 的 9 宫格映射.
    struct Slice {
        float Sx0, Sy0, Sx1, Sy1;
        float Dx0, Dy0, Dx1, Dy1;
    };
    float const SX[4] = {0.0f, L, ImageSize.x() - R, ImageSize.x()};
    float const SY[4] = {0.0f, T, ImageSize.y() - B, ImageSize.y()};
    float const DX[4] = {0.0f, DstL, BoundsSize.x() - DstR, BoundsSize.x()};
    float const DY[4] = {0.0f, DstT, BoundsSize.y() - DstB, BoundsSize.y()};
    for (int Row = 0; Row < 3; ++Row)
    {
        for (int Col = 0; Col < 3; ++Col)
        {
            float const Sx0 = SX[Col], Sy0 = SY[Row], Sx1 = SX[Col + 1], Sy1 = SY[Row + 1];
            float const Dx0 = DX[Col], Dy0 = DY[Row], Dx1 = DX[Col + 1], Dy1 = DY[Row + 1];
            if (Sx1 <= Sx0 || Sy1 <= Sy0 || Dx1 <= Dx0 || Dy1 <= Dy0)
            {
                continue;
            }
            const float W = static_cast<float>(Source->width());
            const float H = static_cast<float>(Source->height());
            Rect UV{SourceUV.X + SourceUV.W * Sx0 / W, SourceUV.Y + SourceUV.H * Sy0 / H,
                    SourceUV.W * (Sx1 - Sx0) / W, SourceUV.H * (Sy1 - Sy0) / H};
            Context.drawImage(Texture, {Dx0, Dy0, Dx1 - Dx0, Dy1 - Dy0}, UV, Tint);
        }
    }
}

void ImageWidget::onPaint(PaintContext& Context) const
{
    ensureLoaded();
    if (!Source || Source->isEmpty())
    {
        return;
    }
    IUIRenderer* Renderer = Context.renderer();
    uint64_t const CurrentVersion = Source->version();
    if (Renderer && UploadedVersion != CurrentVersion)
    {
        // 渲染器切换/设备重建(评审 P1-1): 旧句柄属于旧后端 → 销毁并重建.
        if (Renderer != UploadedRenderer)
        {
            if (UploadedTexture.Value && UploadedRenderer)
            {
                UploadedRenderer->destroyTexture(UploadedTexture);
            }
            UploadedTexture = {};
            UploadedRenderer = Renderer;
        }
        if (!UploadedTexture.Value)
        {
            UploadedTexture = Renderer->createTexture(
                {Source->width(), Source->height(),
                 std::span<uint8_t const>(Source->pixels())});
            if (UploadedTexture.Value == 0)
            {
                // 评审 P1-1: 失败不推进版本 → 下帧重试; 本帧不绘制(旧实现
                // 以 TextureHandle{0} 绘制 → 后端按纯色矩形渲染 → 永久白块).
                UploadedRenderer = Renderer;
                return;
            }
        }
        else
        {
            Renderer->updateTexture(
                UploadedTexture,
                {0, 0, Source->width(), Source->height(),
                 std::span<uint8_t const>(Source->pixels())});
        }
        UploadedVersion = CurrentVersion;
    }
    if (UploadedTexture.Value == 0)
    {
        return;   // 纹理尚未就绪(创建失败/无渲染器): 静默跳过本帧.
    }
    const Vec2f Bounds = bounds().sizeOf();
    // 图片尺寸换算到逻辑点(1 纹素 = 1 设备像素; 与 measure 同规则).
    const float Dpi = effectiveDpiScale() > 0.0f ? effectiveDpiScale() : 1.0f;
    const Vec2f ImgSize{static_cast<float>(Source->width()) / Dpi,
                        static_cast<float>(Source->height()) / Dpi};
    if (NineSlice.Left > 0 || NineSlice.Top > 0 || NineSlice.Right > 0 || NineSlice.Bottom > 0)
    {
        paintNineSlice(Context, UploadedTexture, Bounds, ImgSize);
        return;
    }
    switch (FitMode) {
    case EImageFitMode::Stretch:
        Context.drawImage(UploadedTexture, {ContentOffset.x(), ContentOffset.y(), Bounds.x(), Bounds.y()},
                          SourceUV, Tint);
        break;
    case EImageFitMode::None: {
        const Rect Target{ContentOffset.x() + (Bounds.x() - ImgSize.x()) * FitAnchor.x(),
                          ContentOffset.y() + (Bounds.y() - ImgSize.y()) * FitAnchor.y(),
                          ImgSize.x(), ImgSize.y()};
        Context.drawImage(UploadedTexture, Target, SourceUV, Tint);
        break;
    }
    case EImageFitMode::Contain:
    case EImageFitMode::Cover: {
        Rect const Target = computeContentRect(Bounds, ImgSize);
        Context.drawImage(UploadedTexture,
                          {Target.X + ContentOffset.x(), Target.Y + ContentOffset.y(),
                           Target.W, Target.H},
                          SourceUV, Tint);
        break;
    }
    case EImageFitMode::Repeat: {
        const float StepX = ImgSize.x(), StepY = ImgSize.y();
        if (StepX <= 0 || StepY <= 0)
        {
            break;
        }
        // 评审 P1-3: 起点取"覆盖 0 的平铺格"而非 ContentOffset —— 旧实现
        // offset ≥ 控件宽时整控件空白、0 < offset < 宽时左侧恒空洞; 新实现
        // 任意 offset 下 [0, 宽) × [0, 高) 均被完整覆盖. UV 与 Stretch/Center
        // 一致使用 SourceUV(图集子区域平铺).
        float StartX = std::fmod(ContentOffset.x(), StepX);
        if (StartX > 0.0f)
        {
            StartX -= StepX;
        }
        float StartY = std::fmod(ContentOffset.y(), StepY);
        if (StartY > 0.0f)
        {
            StartY -= StepY;
        }
        size_t Tiles = 0;
        bool Truncated = false;
        for (float Y = StartY; Y < Bounds.y(); Y += StepY)
        {
            for (float X = StartX; X < Bounds.x(); X += StepX)
            {
                if (++Tiles > MaxRepeatTilesPerFrame)
                {
                    Truncated = true;
                    break;
                }
                Context.drawImage(UploadedTexture, {X, Y, StepX, StepY}, SourceUV, Tint);
            }
            if (Truncated)
            {
                break;
            }
        }
        break;
    }
    }
}

} // namespace caelum::ui
