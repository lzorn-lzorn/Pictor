// ImageWidget.hpp — 图片控件(__ui ImageWidget 的收编, 命名依 devnote).
//
// 显示 Image(CPU RGBA8); 支持: 显式尺寸/内容偏移/填充模式(拉伸/平铺/
// 居中)/图集 UV 子区域/越界绘制。纹理经 PaintContext 的渲染器惰性上传
// (变更才重传, 稳态零上传)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Image.hpp>
#include <caelum/widgets/Widget.hpp>

#include <memory>

namespace caelum::ui {

// 图片填充模式.
enum class EImageFillMode : uint8_t {
    Stretch,   // 拉伸填满控件(默认)
    Repeat,    // 平铺(按原始尺寸重复)
    Center,    // 居中, 按原始尺寸不缩放
};

class PICTOR_CORE_API ImageWidget : public LeafWidget {
public:
    ImageWidget() = default;
    explicit ImageWidget(std::shared_ptr<Image> Source);
    // 析构释放 GPU 纹理(评审 P1-2: 此前无析构 → 槽位与显存单调泄漏).
    ~ImageWidget() override;

    void setImage(std::shared_ptr<Image> Source);
    [[nodiscard]] std::shared_ptr<Image> image() const noexcept { return Source; }

    // 渲染器/设备重建后调用: 销毁旧句柄并强制下一帧重新上传(评审 P1-1
    // "全框架无纹理失效通路"的控件级通道; 引擎侧设备丢失时逐控件调用).
    void invalidateTexture();

    // 显式尺寸(默认 = 图片大小); 置零恢复自动.
    void setSize(Vec2f Value);
    void clearSize() noexcept;
    [[nodiscard]] Vec2f size() const noexcept { return ExplicitSize; }

    // 图片内容在控件内的偏移(逻辑单位).
    void setPosition(Vec2f Value);
    [[nodiscard]] Vec2f position() const noexcept { return ContentOffset; }

    void setFillMode(EImageFillMode Mode);
    [[nodiscard]] EImageFillMode fillMode() const noexcept { return FillMode; }

    // 图集: 纹理 UV 子区域(归一化 0..1).
    void setSourceUV(Rect UV);
    [[nodiscard]] Rect sourceUV() const noexcept { return SourceUV; }

    // 是否裁剪到自身边界(默认 true); false 时图片可越界绘制.
    void setClipToBounds(bool Value) noexcept;
    [[nodiscard]] bool isClipToBounds() const noexcept { return ClipToBounds; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    bool shouldClipSelf() const noexcept override { return ClipToBounds; }
    // 纹理失效(评审 P1-1): 设备丢失/渲染器重建 → 销毁旧句柄并强制重传.
    void onInvalidateTextures() override { invalidateTexture(); }

private:
    void invalidateImage();   // 图片内容变化 → 纹理重传 + 重绘

    std::shared_ptr<Image> Source;
    Vec2f ExplicitSize{};          // 0 = 自动(图片大小)
    Vec2f ContentOffset{};
    EImageFillMode FillMode{EImageFillMode::Stretch};
    Rect SourceUV{0, 0, 1, 1};
    bool ClipToBounds{true};
    // 惰性上传缓存(评审 P1-1/P1-2): UploadedRenderer 记录创建句柄的渲染器,
    // 换渲染器/设备丢失时销毁旧句柄并重建; UploadedVersion 对齐
    // Image::version()(覆盖 setImage 与原地 clear/copyFrom 两种变更来源).
    mutable TextureHandle UploadedTexture{};
    mutable IUIRenderer* UploadedRenderer{nullptr};
    mutable uint64_t UploadedVersion{0};
};

} // namespace caelum::ui
