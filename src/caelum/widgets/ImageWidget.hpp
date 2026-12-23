// ImageWidget.hpp — 图片控件(__ui ImageWidget 的收编, 命名依 devnote).
//
// 显示 Image(CPU RGBA8); 支持: 资源路径/图标名惰性加载(source)、填充模式
// (Contain/Cover/Stretch/None/Repeat)、对齐锚点(fit-anchor)、调制色(tint)、
// 白像素透明化(white-transparent)、图集 UV 子区域、九宫格(nine-slice)、
// 显式尺寸/内容偏移/越界绘制。纹理经 PaintContext 的渲染器惰性上传
// (变更才重传, 稳态零上传)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Image.hpp>
#include <caelum/widgets/Widget.hpp>

#include <memory>
#include <string>

namespace caelum::ui {

// 图片填充模式(规格 ImageFit + 既有 Repeat).
enum class EImageFitMode : uint8_t {
    Contain,   // 等比缩放至完整可见(默认留边)
    Cover,     // 等比缩放铺满(超出部分按 fit-anchor 裁剪)
    Stretch,   // 拉伸填满(不保持宽高比)
    None,      // 原始尺寸, 按 fit-anchor 偏移
    Repeat,    // 平铺(按原始尺寸重复; 既有语义)
};

// 图片加载策略(规格 ImageLoading).
enum class EImageLoading : uint8_t {
    Eager,
    Lazy,
};

// 九宫格边距(像素, 源图坐标); 全 0 = 不启用.
struct NineSliceInsets {
    float Left{0};
    float Top{0};
    float Right{0};
    float Bottom{0};
};

class PICTOR_CORE_API ImageWidget : public LeafWidget {
public:
    ImageWidget() = default;
    explicit ImageWidget(std::shared_ptr<Image> Source);
    // 析构释放 GPU 纹理(评审 P1-2: 此前无析构 → 槽位与显存单调泄漏).
    ~ImageWidget() override;

    void setImage(std::shared_ptr<Image> Source);
    [[nodiscard]] std::shared_ptr<Image> image() const noexcept { return Source; }

    // 资源路径/图标名("bg/bg.png" / "folder"; 见 ImageAsset.hpp 约定);
    // 首次绘制时惰性解码(冷路径一次, 失败静默降级为空图).
    void setSource(std::string Value);
    [[nodiscard]] std::string const& source() const noexcept { return SourcePath; }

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

    void setFitMode(EImageFitMode Mode);
    [[nodiscard]] EImageFitMode fitMode() const noexcept { return FitMode; }

    // 对齐锚点(归一化 0..1): 缩放后的内容与控件边界的对齐点(默认 0.5,0.5).
    void setFitAnchor(Vec2f Value);
    [[nodiscard]] Vec2f fitAnchor() const noexcept { return FitAnchor; }

    // 调制色(白色 = 不改变).
    void setTint(Color Value) noexcept;
    [[nodiscard]] Color tint() const noexcept { return Tint; }

    // 白像素透明化(阈值 r,g,b ≥ 250 → alpha 0; 幂等, 作用于当前图片).
    void setWhiteTransparent(bool Value);
    [[nodiscard]] bool isWhiteTransparent() const noexcept { return WhiteTransparent; }

    // 九宫格边距(源图像素坐标); 全 0 = 不启用(直接按 fit 模式绘制).
    void setNineSlice(NineSliceInsets Value);
    [[nodiscard]] NineSliceInsets nineSlice() const noexcept { return NineSlice; }

    // 图集: 纹理 UV 子区域(归一化 0..1).
    void setSourceUV(Rect UV);
    [[nodiscard]] Rect sourceUV() const noexcept { return SourceUV; }

    // 是否裁剪到自身边界(默认 true); false 时图片可越界绘制.
    void setClipToBounds(bool Value) noexcept;
    [[nodiscard]] bool isClipToBounds() const noexcept { return ClipToBounds; }

    // 无障碍/占位文本(规格 alt 字段; 当前仅存储).
    void setAlt(std::string Value) { Alt = std::move(Value); }
    [[nodiscard]] std::string const& alt() const noexcept { return Alt; }

    // 是否保持宽高比(fit=None 时忽略; 已由 Contain/Cover 语义覆盖, 存储).
    void setPreserveAspect(bool Value) noexcept { PreserveAspect = Value; }
    [[nodiscard]] bool preserveAspect() const noexcept { return PreserveAspect; }

    // 加载策略(json "loading": "Eager" | "Lazy"); Lazy 预留: 当前均首帧加载.
    void setLoading(EImageLoading Value) noexcept { Loading = Value; }
    [[nodiscard]] EImageLoading loading() const noexcept { return Loading; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    bool shouldClipSelf() const noexcept override { return ClipToBounds; }
    // 纹理失效(评审 P1-1): 设备丢失/渲染器重建 → 销毁旧句柄并强制重传.
    void onInvalidateTextures() override { invalidateTexture(); }

private:
    void invalidateImage();   // 图片内容变化 → 纹理重传 + 重绘
    // 惰性加载 source 路径 + white-transparent 处理(幂等).
    void ensureLoaded() const;
    // 按 fit/fit-anchor 计算内容矩形(控件局部坐标).
    [[nodiscard]] Rect computeContentRect(Vec2f BoundsSize, Vec2f ImageSize) const;
    // 九宫格绘制(源图 9 区块 → 目标矩形对应区块).
    void paintNineSlice(PaintContext& Context, TextureHandle Texture, Vec2f BoundsSize,
                        Vec2f ImageSize) const;

    mutable std::shared_ptr<Image> Source;
    std::string SourcePath;
    mutable bool SourceLoadTried{false};
    Vec2f ExplicitSize{};          // 0 = 自动(图片大小)
    Vec2f ContentOffset{};
    EImageFitMode FitMode{EImageFitMode::Stretch};
    Vec2f FitAnchor{0.5f, 0.5f};
    Color Tint{1, 1, 1, 1};
    bool WhiteTransparent{false};
    NineSliceInsets NineSlice{};
    Rect SourceUV{0, 0, 1, 1};
    bool ClipToBounds{true};
    std::string Alt;
    bool PreserveAspect{true};
    EImageLoading Loading{EImageLoading::Eager};
    // 惰性上传缓存(评审 P1-1/P1-2): UploadedRenderer 记录创建句柄的渲染器,
    // 换渲染器/设备丢失时销毁旧句柄并重建; UploadedVersion 对齐
    // Image::version()(覆盖 setImage 与原地 clear/copyFrom 两种变更来源).
    mutable TextureHandle UploadedTexture{};
    mutable IUIRenderer* UploadedRenderer{nullptr};
    mutable uint64_t UploadedVersion{0};
};

} // namespace caelum::ui
