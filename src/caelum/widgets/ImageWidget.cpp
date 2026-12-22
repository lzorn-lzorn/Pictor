#include <caelum/widgets/ImageWidget.hpp>

#include <caelum/PaintContext.hpp>

#include <cmath>

namespace caelum::ui {

namespace {
// Repeat 填充单帧平铺上限(评审 P1-3): 1×1 纹理 + 大控件不再产生百万级
// 顶点尖峰; 超限部分静默截断(降级不崩溃, 与加载器语义一致).
constexpr size_t MaxRepeatTilesPerFrame = 4096;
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

void ImageWidget::setFillMode(EImageFillMode Mode)
{
    if (FillMode == Mode)
    {
        return;
    }
    FillMode = Mode;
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

Vec2f ImageWidget::onMeasure(MeasureConstraints) const
{
    if (ExplicitSize.x() > 0 && ExplicitSize.y() > 0)
    {
        return ExplicitSize;
    }
    if (!Source || Source->isEmpty())
    {
        return {};
    }
    // 原生分辨率: 1 纹素 = 1 设备像素 → 自动尺寸(逻辑点) = 像素尺寸 / DpiScale.
    const float Dpi = effectiveDpiScale() > 0.0f ? effectiveDpiScale() : 1.0f;
    return {static_cast<float>(Source->width()) / Dpi,
            static_cast<float>(Source->height()) / Dpi};
}

void ImageWidget::onPaint(PaintContext& Context) const
{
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
    switch (FillMode) {
    case EImageFillMode::Stretch:
        Context.drawImage(UploadedTexture, {ContentOffset.x(), ContentOffset.y(), Bounds.x(), Bounds.y()}, SourceUV);
        break;
    case EImageFillMode::Center: {
        const Rect Target{ContentOffset.x() + (Bounds.x() - ImgSize.x()) * 0.5f,
                          ContentOffset.y() + (Bounds.y() - ImgSize.y()) * 0.5f,
                          ImgSize.x(), ImgSize.y()};
        Context.drawImage(UploadedTexture, Target, SourceUV);
        break;
    }
    case EImageFillMode::Repeat: {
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
                Context.drawImage(UploadedTexture, {X, Y, StepX, StepY}, SourceUV);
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
