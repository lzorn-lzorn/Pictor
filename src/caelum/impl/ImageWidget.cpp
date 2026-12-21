#include <caelum/ImageWidget.hpp>

#include <caelum/PaintContext.hpp>

namespace caelum::ui {

ImageWidget::ImageWidget(std::shared_ptr<Image> Source) : Source(std::move(Source)) {}

void ImageWidget::setImage(std::shared_ptr<Image> Source) {
    if (this->Source == Source) {
        return;
    }
    this->Source = std::move(Source);
    ++SourceVersion;
    invalidateImage();
}

void ImageWidget::setSize(Vec2f Value) {
    if (ExplicitSize == Value) {
        return;
    }
    ExplicitSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

void ImageWidget::clearSize() noexcept {
    if (ExplicitSize == Vec2f{}) {
        return;
    }
    ExplicitSize = {};
    invalidate(EInvalidationReason::IVisual);
}

void ImageWidget::setPosition(Vec2f Value) {
    if (ContentOffset == Value) {
        return;
    }
    ContentOffset = Value;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setFillMode(EImageFillMode Mode) {
    if (FillMode == Mode) {
        return;
    }
    FillMode = Mode;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setSourceUV(Rect UV) {
    if (SourceUV == UV) {
        return;
    }
    SourceUV = UV;
    invalidate(EInvalidationReason::Paint);
}

void ImageWidget::setClipToBounds(bool Value) noexcept {
    if (ClipToBounds == Value) {
        return;
    }
    ClipToBounds = Value;
    invalidate(EInvalidationReason::Clipping);
}

void ImageWidget::invalidateImage() {
    UploadedTexture = {};
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

Vec2f ImageWidget::onMeasure(MeasureConstraints) const {
    if (ExplicitSize.x() > 0 && ExplicitSize.y() > 0) {
        return ExplicitSize;
    }
    if (!Source || Source->isEmpty()) {
        return {};
    }
    // 原生分辨率: 1 纹素 = 1 设备像素 → 自动尺寸(逻辑点) = 像素尺寸 / DpiScale.
    const float Dpi = effectiveDpiScale() > 0.0f ? effectiveDpiScale() : 1.0f;
    return {static_cast<float>(Source->width()) / Dpi,
            static_cast<float>(Source->height()) / Dpi};
}

void ImageWidget::onPaint(PaintContext& Context) const {
    if (!Source || Source->isEmpty()) {
        return;
    }
    IUIRenderer* Renderer = Context.renderer();
    if (Renderer && UploadedVersion != SourceVersion) {
        // 惰性上传: 仅图像内容变更时整张创建/更新(动画逐帧重绘不再逐帧上传).
        if (!UploadedTexture.Value) {
            UploadedTexture = Renderer->createTexture(
                {Source->width(), Source->height(),
                 std::span<uint8_t const>(Source->pixels())});
        } else {
            Renderer->updateTexture(
                UploadedTexture,
                {0, 0, Source->width(), Source->height(),
                 std::span<uint8_t const>(Source->pixels())});
        }
        UploadedVersion = SourceVersion;
    }
    const Vec2f Bounds = bounds().sizeOf();
    // 图片尺寸换算到逻辑点(1 纹素 = 1 设备像素; 与 measure 同规则).
    const float Dpi = effectiveDpiScale() > 0.0f ? effectiveDpiScale() : 1.0f;
    const Vec2f ImgSize{static_cast<float>(Source->width()) / Dpi,
                        static_cast<float>(Source->height()) / Dpi};
    const Rect Full{0, 0, 1, 1};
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
        if (StepX <= 0 || StepY <= 0) {
            break;
        }
        for (float Y = ContentOffset.y(); Y < Bounds.y(); Y += StepY) {
            for (float X = ContentOffset.x(); X < Bounds.x(); X += StepX) {
                Context.drawImage(UploadedTexture, {X, Y, StepX, StepY}, Full);
            }
        }
        break;
    }
    }
    (void)SourceUV;
}

} // namespace caelum::ui
