// UIRenderer.cpp — UI 渲染器(绘制列表 → GPU 命令)。
// ============================================================================
//
// 两条模式路径的唯一 GPU 下沉点:
//   prepare(List(s), ReuseBuffers) —— 上传顶点/索引(保留模式且未变则跳过);
//   record(CommandList, W, H, LW, LH, Format) —— 在 UI Pass 渲染作用域内录制。
//
// 多列表: prepare(std::span<UIDrawList const>) 把一帧内多张绘制列表按序紧密
//   拼接进同一 VB/IB(容量按总尺寸倍增), 每条 UIDrawCommand 的 FirstVertex/
//   FirstIndex 加上该列表在合并中的基偏移; record 依次录制合并后的全部命令。
//   单列表 prepare 为 span 长度 1 的兼容重载, 委托多列表版本。
//
// 渲染目标格式: record() 的 BackbufferFormat 参数(SceneRenderGraph 以
//   View.BackbufferFormat 传入真实目标格式)即管线签名格式 —— 实时 = 交换链
//   BGRA8_sRGB, 离线 = OfflineSession 设置格式(RGBA8_UNorm / RGBA32_Float)。
//   管线在 ensurePipeline 按格式缓存, 无任何硬编码格式假设。色彩语义与
//   scene 路径保持一致: 着色器输出线性值, BGRA8_sRGB 目标由硬件在写入时
//   编码为 sRGB, UNorm 目标原样量化存储 —— UI 自身不做颜色空间转换,
//   离线与实时共享同一份 ui_rect 着色器(混合在线性空间进行, 两目标一致)。
//
// 资源策略(全部懒建, 首次 record 时完成):
//   白图    1x1 RGBA8 + CPUToGPU staging, 一次性屏障拷贝(Undefined→CopyDst
//           →ShaderReadOnly);
//   管线    ui_rect 着色器 + 渲染签名(颜色格式 = 目标格式, 无深度, 1x MSAA),
//           标准 alpha 混合(One / OneMinusSrcAlpha), 顶点输入 3 属性
//           (Float2@0 位置 / Float2@8 UV / Float4@16 颜色, stride 32);
//   Set0   视口 UBO(64B 正交投影, CPUToGPU 持久映射);
//   Set1   白图合成采样器;
//   push    32B 每命令参数(圆角/纹理开关/矩形)。

#include <mirfak/ui/UIRenderer.hpp>

#include <mirfak/shaders/ShaderLibrary.hpp>
#include <mirfak/shaders/ShaderManifest.hpp> // UIRectShader 注册表键
#include <mirfak/ui/UIShaderLayout.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace pictor::mirfak::ui {

namespace {

    /** @brief UIVertex 内存布局契约(与管线顶点输入一致)。 */
    static_assert(sizeof(UIVertex) == 32, "UIVertex 必须为 32 字节");
    static_assert(offsetof(UIVertex, U) == 8, "UV 偏移必须为 8");
    static_assert(offsetof(UIVertex, R) == 16, "颜色偏移必须为 16");

    /** @brief 白图像素(不透明白)。 */
    inline constexpr uint8_t WhitePixel[4]{255, 255, 255, 255};

} // namespace

// 注册纹理(槽位 1..N; 0 = 白图).
struct RegisteredTexture {
    std::shared_ptr<rhi::RTexture> Texture;
    std::shared_ptr<rhi::RImageView> View;
    std::shared_ptr<rhi::RSampler> Sampler;
    std::shared_ptr<rhi::RBindGroup> Set1;
    uint32_t Width{0};
    uint32_t Height{0};
    bool Uploaded{false};
};

struct UIRenderer::Impl
{
    rhi::RDevice* Device{nullptr};
    shaders::ShaderLibrary ShaderLib; // 模块缓存(与 RenderBackend 各自独立)

    // ---- 顶点/索引缓冲(CPUToGPU 持久映射, 按需倍增) ----
    std::shared_ptr<rhi::RBuffer> VB, IB;
    rhi::DeviceSizeType VBCapacity{0}, IBCapacity{0};

    // ---- 已上传的绘制命令元数据(record 消费) ----
    std::vector<UIDrawCommand> Commands;
    std::vector<Rect> CommandRects; // 命令矩形(由顶点区间推导, 供 push constants)
    size_t VertexCount{0}, IndexCount{0};

    // ---- 上一帧各列表顶点/索引数(多列表复用校验: 列表组成与逐列表尺寸
    //      序列必须与上一帧一致才能复用, 防止列表增删/重排后误用旧缓冲) ----
    std::vector<size_t> UploadedListVertexCounts;
    std::vector<size_t> UploadedListIndexCounts;

    // ---- 注册纹理(槽位 1..N; 0 = 白图) ----
    std::vector<RegisteredTexture> Textures;
    uint32_t BoundTextureSlot{0};   // record() 内当前绑定的 Set1 槽位

    // ---- 白图(1x1)与 staging ----
    std::shared_ptr<rhi::RTexture> WhiteTexture;
    std::shared_ptr<rhi::RImageView> WhiteView;
    std::shared_ptr<rhi::RSampler> WhiteSampler;
    std::shared_ptr<rhi::RBuffer> WhiteStaging;
    bool WhiteReady{false};

    // ---- 布局 / 绑定 ----
    std::shared_ptr<rhi::RBindGroupLayout> UboLayout, TexLayout;
    std::shared_ptr<rhi::RPipelineLayout> Layout;
    std::shared_ptr<rhi::RBuffer> Ubo; // 64B 视口 UBO(持久映射)
    std::shared_ptr<rhi::RBindGroup> Set0, Set1;

    // ---- 管线缓存(按渲染目标格式; key = static_cast<uint32_t>(格式)) ----
    std::unordered_map<uint32_t, std::shared_ptr<rhi::RPipeline>> Pipelines;

    // 目标格式: 由 record() 每帧以真实渲染目标格式写入(实时 = 交换链
    // BGRA8_sRGB, 离线 = OfflineSession 设置格式如 RGBA8_UNorm);
    // 未写入前为 Undefined —— ensurePipeline 拒绝以 Undefined 建管线,
    // 不留任何硬编码格式兜底。
    rhi::EFormat TargetFormat{rhi::EFormat::Undefined};

    explicit Impl(rhi::RDevice& InDevice) : Device(&InDevice) {}

    void ensureWhiteTexture();   // prepare 内调用: 一次性转移提交(渲染通道外)
    void ensureBindLayouts();
    void uploadPixels(RegisteredTexture const& Reg, uint32_t X, uint32_t Y, uint32_t W,
                      uint32_t H, std::span<uint8_t const> Pixels);
    [[nodiscard]] std::shared_ptr<rhi::RPipeline> ensurePipeline();
};

// ============================================================================

UIRenderer::UIRenderer(rhi::RDevice& InDevice)
    // 注: 成员名 Impl 与嵌套类型 Impl 同名, 模板实参需用 elaborated-type-specifier
    : Impl(std::make_unique<struct UIRenderer::Impl>(InDevice))
    , Device(&InDevice)
{
}

UIRenderer::~UIRenderer()
{
    // 后向指针置空(Impl 持有真实设备引用; 同时满足头文件 Device 成员的使用)
    Device = nullptr;
}

bool UIRenderer::prepare(std::span<UIDrawList const> Lists, bool ReuseBuffers)
{
    // ---- 1) 预扫描: 总尺寸与活跃列表数(空命令列表不参与合并) ----
    uint64_t TotalVertices = 0;
    uint64_t TotalIndices  = 0;
    size_t   ActiveCount   = 0;
    for (UIDrawList const& List : Lists) {
        if (List.Commands.empty()) {
            continue;   // 无命令的列表不贡献顶点/索引, 直接跳过
        }
        ++ActiveCount;
        TotalVertices += List.Vertices.size();
        TotalIndices  += List.Indices.size();
    }
    if (ActiveCount == 0) {
        return false;
    }
    Impl->ensureWhiteTexture();   // 一次性白图上传(渲染通道外, 见实现注释)

    // ---- 2) 复用判定(保留模式): ReuseBuffers && 全部列表未变更 && 列表组成
    //        与逐列表尺寸序列同上一帧 && 容量足够。组成检查严格于"总尺寸
    //        相符"(列表增删/重排但总量相同也重建), 确保复用永不错位。----
    bool Reuse = ReuseBuffers;
    if (Reuse) {
        for (UIDrawList const& List : Lists) {
            if (List.Changed) {
                Reuse = false;
                break;
            }
        }
    }
    if (Reuse && ActiveCount != Impl->UploadedListVertexCounts.size()) {
        Reuse = false;
    }
    if (Reuse) {
        size_t Slot = 0;
        for (UIDrawList const& List : Lists) {
            if (List.Commands.empty()) {
                continue;
            }
            if (List.Vertices.size() != Impl->UploadedListVertexCounts[Slot]
                || List.Indices.size() != Impl->UploadedListIndexCounts[Slot]) {
                Reuse = false;
                break;
            }
            ++Slot;
        }
    }
    uint64_t const VNeed = TotalVertices * sizeof(UIVertex);
    uint64_t const INeed = TotalIndices * sizeof(uint32_t);
    if (Reuse && (VNeed > Impl->VBCapacity || INeed > Impl->IBCapacity)) {
        Reuse = false;
    }

    if (!Reuse) {
        // ---- 3) 容量按总尺寸倍增(旧缓冲直接 reset 交还设备) ----
        if (Impl->VBCapacity < VNeed) {
            uint64_t const NewCap = std::max(Impl->VBCapacity * 2, VNeed);
            rhi::BufferDescriptor Desc;
            Desc.Size               = NewCap;
            Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Vertex);
            Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName          = "UI_VertexBuffer";
            Impl->VB = Impl->Device->createBuffer(Desc);
            if (!Impl->VB) {
                return false;
            }
            Impl->VBCapacity = NewCap;
        }
        if (Impl->IBCapacity < INeed) {
            uint64_t const NewCap = std::max(Impl->IBCapacity * 2, INeed);
            rhi::BufferDescriptor Desc;
            Desc.Size               = NewCap;
            Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Index);
            Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName          = "UI_IndexBuffer";
            Impl->IB = Impl->Device->createBuffer(Desc);
            if (!Impl->IB) {
                return false;
            }
            Impl->IBCapacity = NewCap;
        }

        // ---- 4) 上传: 各列表按序紧密拼接进共享 VB/IB(单次映射) ----
        if (VNeed > 0) {
            void* Mapped = Impl->VB->map();
            if (!Mapped) {
                return false;
            }
            uint64_t VertexOffset = 0;
            for (UIDrawList const& List : Lists) {
                if (List.Commands.empty() || List.Vertices.empty()) {
                    continue;
                }
                uint64_t const Bytes = uint64_t(List.Vertices.size()) * sizeof(UIVertex);
                std::memcpy(static_cast<std::byte*>(Mapped) + VertexOffset, List.Vertices.data(), Bytes);
                VertexOffset += Bytes;
            }
            Impl->VB->unmap();
        }
        if (INeed > 0) {
            void* Mapped = Impl->IB->map();
            if (!Mapped) {
                return false;
            }
            uint64_t IndexOffset = 0;
            for (UIDrawList const& List : Lists) {
                if (List.Commands.empty() || List.Indices.empty()) {
                    continue;
                }
                uint64_t const Bytes = uint64_t(List.Indices.size()) * sizeof(uint32_t);
                std::memcpy(static_cast<std::byte*>(Mapped) + IndexOffset, List.Indices.data(), Bytes);
                IndexOffset += Bytes;
            }
            Impl->IB->unmap();
        }
    }

    // ---- 5) 命令元数据合并(复用与重建路径都执行, record 依赖): 每条命令
    //        加本列表基偏移; 命令矩形用偏移前的源区间从源列表顶点推导 ----
    Impl->Commands.clear();
    Impl->CommandRects.clear();
    size_t CommandTotal = 0;
    for (UIDrawList const& List : Lists) {
        if (!List.Commands.empty()) {
            CommandTotal += List.Commands.size();
        }
    }
    Impl->Commands.reserve(CommandTotal);
    Impl->CommandRects.reserve(CommandTotal);

    uint32_t VertexBase = 0;   // 本列表在合并 VB 中的顶点基偏移
    uint32_t IndexBase  = 0;   // 本列表在合并 IB 中的索引基偏移
    for (UIDrawList const& List : Lists) {
        if (List.Commands.empty()) {
            continue;
        }
        for (UIDrawCommand const& Command : List.Commands) {
            UIDrawCommand Merged = Command;
            Merged.FirstVertex += VertexBase;
            Merged.FirstIndex  += IndexBase;
            Impl->Commands.push_back(Merged);

            Rect CommandBounds{0.0f, 0.0f, 0.0f, 0.0f};
            if (Command.VertexCount > 0
                && uint64_t(Command.FirstVertex) + Command.VertexCount <= List.Vertices.size()) {
                UIVertex const& First = List.Vertices[Command.FirstVertex];
                float MinX = First.X, MinY = First.Y, MaxX = First.X, MaxY = First.Y;
                for (uint32_t I = 1; I < Command.VertexCount; ++I) {
                    UIVertex const& V = List.Vertices[Command.FirstVertex + I];
                    MinX = std::min(MinX, V.X);
                    MinY = std::min(MinY, V.Y);
                    MaxX = std::max(MaxX, V.X);
                    MaxY = std::max(MaxY, V.Y);
                }
                CommandBounds = Rect{MinX, MinY, std::max(0.0f, MaxX - MinX), std::max(0.0f, MaxY - MinY)};
            }
            Impl->CommandRects.push_back(CommandBounds);
        }
        VertexBase += static_cast<uint32_t>(List.Vertices.size());
        IndexBase  += static_cast<uint32_t>(List.Indices.size());
    }

    // ---- 6) 帧末状态: 总计数 + 逐列表尺寸序列(供下帧复用校验) ----
    // 注: Changed 标志只读不写 —— record 后由调用方负责清 Changed(现有约定)。
    Impl->VertexCount = TotalVertices;
    Impl->IndexCount  = TotalIndices;
    Impl->UploadedListVertexCounts.clear();
    Impl->UploadedListIndexCounts.clear();
    Impl->UploadedListVertexCounts.reserve(ActiveCount);
    Impl->UploadedListIndexCounts.reserve(ActiveCount);
    for (UIDrawList const& List : Lists) {
        if (List.Commands.empty()) {
            continue;
        }
        Impl->UploadedListVertexCounts.push_back(List.Vertices.size());
        Impl->UploadedListIndexCounts.push_back(List.Indices.size());
    }
    return true;
}

bool UIRenderer::prepare(UIDrawList const& List, bool ReuseBuffers)
{
    // 单列表兼容重载: 委托多列表版本(span 长度 1), 行为与旧 API 完全一致。
    std::span<UIDrawList const> const Lists{&List, 1};
    return prepare(Lists, ReuseBuffers);
}

void UIRenderer::record(rhi::RCommandList& CommandList, uint32_t Width, uint32_t Height,
                        uint32_t LogicalWidth, uint32_t LogicalHeight, rhi::EFormat BackbufferFormat)
{
    if (Impl->Commands.empty() || Impl->VertexCount == 0 || Impl->IndexCount == 0) {
        return;
    }
    Impl->TargetFormat = BackbufferFormat;   // 管线签名 = 真实渲染目标格式(实时/离线一致)

    // 白图上传已在 prepare()(渲染通道外)完成
    Impl->ensureBindLayouts();
    std::shared_ptr<rhi::RPipeline> const Pipeline = Impl->ensurePipeline();
    if (!Impl->WhiteReady || !Impl->Layout || !Impl->Ubo || !Impl->Set0 || !Impl->Set1
        || !Impl->VB || !Impl->IB || !Pipeline) {
        return; // 资源尚未就绪(下帧重试)
    }

    // ---- Set0 UBO: 正交投影(列主序 16 分量) ----
    UIViewportUniforms Uniforms{};
    float const LW = LogicalWidth > 0 ? static_cast<float>(LogicalWidth) : 1.0f;
    float const LH = LogicalHeight > 0 ? static_cast<float>(LogicalHeight) : 1.0f;
    // 正交投影(逻辑 Y 向下 → NDC): Vulkan 视口把 NDC y=-1 映到帧缓冲顶部,
    // 故 y=0(逻辑顶)→ NDC -1 需正系数 +2/LH、平移 -1(旧 -2/LH/+1 会上下颠倒)。
    // col0=(2/LW,0,0,0) col1=(0,+2/LH,0,0) col2=(0,0,1,0) col3=(-1,-1,0,1)
    Uniforms.Projection[0]  = 2.0f / LW;
    Uniforms.Projection[5]  = 2.0f / LH;
    Uniforms.Projection[10] = 1.0f;
    Uniforms.Projection[12] = -1.0f;
    Uniforms.Projection[13] = -1.0f;
    Uniforms.Projection[15] = 1.0f;
    void* Mapped = Impl->Ubo->map();
    if (Mapped) {
        std::memcpy(Mapped, &Uniforms, sizeof(Uniforms));
        Impl->Ubo->unmap();
    }

    // ---- 管线/绑定(视口为动态状态, 每次录制显式设置) ----
    rhi::Viewport const Viewport{0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height), 0.0f, 1.0f};
    CommandList.setViewports(std::span<rhi::Viewport const>(&Viewport, 1));

    CommandList.bindPipeline(Pipeline);
    std::shared_ptr<rhi::RBindGroup> const Groups[2]{Impl->Set0, Impl->Set1};
    CommandList.bindBindGroups(Impl->Layout, 0, Groups, {});
    rhi::VertexBufferBinding const VertexBinding{Impl->VB, 0};
    CommandList.bindVertexBuffers(0, std::span<rhi::VertexBufferBinding const>(&VertexBinding, 1));
    CommandList.bindIndexBuffer(Impl->IB, 0, rhi::EIndexFormat::UInt32);

    // ---- 逐命令: scissor + push constants + drawIndexed ----
    rhi::RenderArea const FullScreen{0, 0, Width, Height};
    Impl->BoundTextureSlot = 0;
    for (size_t I = 0; I < Impl->Commands.size(); ++I) {
        UIDrawCommand const& Command = Impl->Commands[I];
        Rect const& CmdRect         = Impl->CommandRects[I];

        if (std::getenv("MIRFAK_UI_DUMP") != nullptr && I < 20) {
            std::fprintf(stderr,
                         "[ui-dump] #%zu clip=%s rect=(%.1f,%.1f,%.1f,%.1f) radius=%.1f tex=%u "
                         "firstV=%u vcount=%u firstI=%u icount=%u textured=%d\n",
                         I, Command.Clip ? "yes" : "no",
                         CmdRect.X, CmdRect.Y, CmdRect.Width, CmdRect.Height,
                         Command.CornerRadius, Command.TextureSlot,
                         Command.FirstVertex, Command.VertexCount,
                         Command.FirstIndex, Command.IndexCount, Command.Textured ? 1 : 0);
        }

        // 纹理槽位切换 → 重绑 Set1(白图兜底).
        if (Command.TextureSlot != Impl->BoundTextureSlot) {
            std::shared_ptr<rhi::RBindGroup> TexSet = Impl->Set1;
            if (Command.TextureSlot > 0 && Command.TextureSlot <= Impl->Textures.size() &&
                Impl->Textures[Command.TextureSlot - 1].Set1) {
                TexSet = Impl->Textures[Command.TextureSlot - 1].Set1;
            }
            if (TexSet) {
                std::shared_ptr<rhi::RBindGroup> const TexGroups[2]{ Impl->Set0, TexSet };
                CommandList.bindBindGroups(Impl->Layout, 0, TexGroups, {});
                Impl->BoundTextureSlot = Command.TextureSlot;
            }
        }

        // 裁剪矩形: 命令里的 Clip 与顶点同为逻辑坐标 → 按 像素/逻辑 比例缩放到
        // 像素后 clamp 到目标(DPI=1 时比例 1, 与原行为一致); 无裁剪 → 全屏.
        rhi::RenderArea Area = FullScreen;
        if (Command.Clip) {
            float const ScaleX = Width / LW;
            float const ScaleY = Height / LH;
            int32_t const X0 = static_cast<int32_t>(std::clamp(Command.Clip->X * ScaleX, 0.0f, static_cast<float>(Width)));
            int32_t const Y0 = static_cast<int32_t>(std::clamp(Command.Clip->Y * ScaleY, 0.0f, static_cast<float>(Height)));
            int32_t const X1 = static_cast<int32_t>(std::clamp(Command.Clip->right() * ScaleX, 0.0f, static_cast<float>(Width)));
            int32_t const Y1 = static_cast<int32_t>(std::clamp(Command.Clip->bottom() * ScaleY, 0.0f, static_cast<float>(Height)));
            Area = rhi::RenderArea{X0, Y0,
                                   static_cast<uint32_t>(std::max(0, X1 - X0)),
                                   static_cast<uint32_t>(std::max(0, Y1 - Y0))};
        }
        CommandList.setScissors(std::span<rhi::RenderArea const>(&Area, 1));

        UiPushConstants Push{};
        Push.Params = {Command.CornerRadius, Command.Textured ? 1.0f : 0.0f, 1.0f, 0.0f};
        Push.Rect   = {CmdRect.X, CmdRect.Y, CmdRect.right(), CmdRect.bottom()};
        CommandList.pushConstants(Impl->Layout,
                          infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex) | rhi::EShaderStage_t::Pixel,
                          0,
                          std::span<std::byte const>(reinterpret_cast<std::byte const*>(&Push), sizeof(Push)));
        // 索引缓冲内是绝对索引(PushRect 生成), VertexOffset 必须为 0,
        // 否则每条命令会按双重偏移采样到后续命令的顶点(整批错位绘制)。
        CommandList.drawIndexed(Command.IndexCount, 1, Command.FirstIndex, 0);
    }

    // 恢复全屏 scissor(离开 UI Pass 前的干净状态)
    CommandList.setScissors(std::span<rhi::RenderArea const>(&FullScreen, 1));
}

void UIRenderer::invalidateDeviceResources() noexcept
{
    Impl->Pipelines.clear();
    Impl->ShaderLib.invalidateDeviceResources();
    Impl->WhiteReady = false;
    Impl->WhiteTexture.reset();
    Impl->WhiteView.reset();
    Impl->WhiteSampler.reset();
    Impl->WhiteStaging.reset();
    Impl->Set0.reset();
    Impl->Set1.reset();
    Impl->Layout.reset();
    Impl->UboLayout.reset();
    Impl->TexLayout.reset();
    Impl->Ubo.reset();
    Impl->VB.reset();
    Impl->IB.reset();
    Impl->VBCapacity = 0;
    Impl->IBCapacity = 0;
    Impl->Commands.clear();
    Impl->CommandRects.clear();
    Impl->UploadedListVertexCounts.clear();
    Impl->UploadedListIndexCounts.clear();
    Impl->VertexCount = 0;
    Impl->IndexCount  = 0;
}

// ============================================================================
// Impl 内部: 资源懒建
// ============================================================================

void UIRenderer::Impl::ensureWhiteTexture()
{
    if (WhiteReady) {
        return;
    }
    if (!WhiteTexture) {
        rhi::TextureDescriptor Desc;
        Desc.Image.Format       = rhi::EFormat::RGBA8_UNorm;
        Desc.Image.Dimension    = rhi::EImageDimension::Texture2D;
        Desc.Image.Width        = 1;
        Desc.Image.Height       = 1;
        Desc.Image.Depth        = 1;
        Desc.Image.MipLevels    = 1;
        Desc.Image.ArrayLayers  = 1;
        Desc.Image.Samples      = rhi::ESampleCount::Count1;
        Desc.Image.Usage        = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled) | rhi::EImageUsage_t::TransferDst;
        Desc.Image.SharingMode  = rhi::ESharingMode::Exclusive;
        Desc.Image.Tiling       = rhi::EImageTiling::Optimal;
        Desc.Image.MemoryUsage  = rhi::EMemoryUsage::GPUOnly;
        Desc.Sampler.MinFilter  = rhi::EFilterMode::Linear;
        Desc.Sampler.MagFilter  = rhi::EFilterMode::Linear;
        Desc.Sampler.MipFilter  = rhi::EFilterMode::Linear;
        Desc.Sampler.AddressU   = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.Sampler.AddressV   = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.Sampler.AddressW   = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.DebugName          = "UI_WhiteTexture";
        WhiteTexture = Device->createTexture(Desc);
        if (!WhiteTexture) {
            return;
        }
        WhiteView    = WhiteTexture->getImageView();
        WhiteSampler = WhiteTexture->getSampler();
    }
    if (!WhiteStaging) {
        rhi::BufferDescriptor Desc;
        Desc.Size               = sizeof(WhitePixel);
        Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferSrc);
        Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
        Desc.PersistentlyMapped = true;
        Desc.DebugName          = "UI_WhiteStaging";
        WhiteStaging = Device->createBuffer(Desc);
        if (!WhiteStaging) {
            return;
        }
        void* Mapped = WhiteStaging->map();
        if (!Mapped) {
            return;
        }
        std::memcpy(Mapped, WhitePixel, sizeof(WhitePixel));
        WhiteStaging->unmap();
    }

    // 一次性上传: 独立转移命令列表 + 提交 + 等待。必须在渲染通道外执行
    // (VUID-vkCmdPipelineBarrier2-oldLayout-01181: 动态渲染实例内不允许
    //  布局转换; 白图上传只在设备生命周期内发生一次, 同步等待可接受)。
    // 注: 白图是 RGBA8_UNorm 采样纹理(不是渲染目标), 本路径与 backbuffer
    //     格式无关 —— 离线/实时共用, 无需按目标格式分支。
    try {
        auto CommandList = Device->createCommandList();
        if (!CommandList) {
            return;
        }
        CommandList->begin();
        rhi::ImageBarrier ToCopyDst{
            WhiteTexture->getImage(),
            rhi::EResourceState::Undefined,
            rhi::EResourceState::CopyDst,
            {rhi::EImageAspect::Color, 0, 1, 0, 1},
            std::nullopt,
            std::nullopt,
        };
        CommandList->imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopyDst, 1));
        rhi::BufferImageCopyRegion Region;
        Region.BufferOffset      = 0;
        Region.BufferRowLength   = 0; // 紧密排列
        Region.BufferImageHeight = 0;
        Region.Image             = {rhi::EImageAspect::Color, 0, 1, 0, 1};
        Region.ImageOffset       = {0, 0, 0};
        Region.ImageExtent       = {1, 1, 1};
        CommandList->copyBufferToImage(WhiteStaging, WhiteTexture->getImage(),
                               std::span<rhi::BufferImageCopyRegion const>(&Region, 1));
        rhi::ImageBarrier ToRead{
            WhiteTexture->getImage(),
            rhi::EResourceState::CopyDst,
            rhi::EResourceState::ShaderReadOnly,
            {rhi::EImageAspect::Color, 0, 1, 0, 1},
            std::nullopt,
            std::nullopt,
        };
        CommandList->imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
        CommandList->end();

        auto Queue = Device->getQueue(rhi::ECommandQueueType::Graphics);
        if (!Queue) {
            return;
        }
        auto Fence = Device->createFence(false);
        std::array<std::shared_ptr<rhi::RCommandList>, 1> const Lists{ CommandList };
        rhi::QueueSubmitDescriptor Submit;
        Submit.CommandLists = Lists;
        Submit.Fence        = Fence;
        Queue->submit(Submit);
        (void)Fence->wait();
        Fence->reset();
        WhiteReady = true;
    } catch (std::exception const& Error) {
        std::fprintf(stderr, "UIRenderer: 白图上传失败: %s\n", Error.what());
    }
}

// 同步上传 RGBA8 到纹理(整张或子矩形; 独立命令列表 + 等待, 冷路径).
void UIRenderer::Impl::uploadPixels(RegisteredTexture const& Reg, uint32_t X, uint32_t Y,
                                    uint32_t W, uint32_t H, std::span<uint8_t const> Pixels) {
    if (!Reg.Texture || !Device || W == 0 || H == 0) {
        return;
    }
    rhi::BufferDescriptor Desc;
    Desc.Size               = static_cast<rhi::DeviceSizeType>(W) * H * 4;
    Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferSrc);
    Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
    Desc.PersistentlyMapped = true;
    Desc.DebugName          = "UI_TexStaging";
    std::shared_ptr<rhi::RBuffer> Staging = Device->createBuffer(Desc);
    if (!Staging) {
        return;
    }
    void* Mapped = Staging->map();
    if (!Mapped) {
        return;
    }
    std::memcpy(Mapped, Pixels.data(), Desc.Size);
    Staging->unmap();
    try {
        auto CommandList = Device->createCommandList();
        if (!CommandList) {
            return;
        }
        CommandList->begin();
        rhi::ImageBarrier ToCopyDst{
            Reg.Texture->getImage(),
            Reg.Uploaded ? rhi::EResourceState::ShaderReadOnly : rhi::EResourceState::Undefined,
            rhi::EResourceState::CopyDst,
            {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
        CommandList->imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopyDst, 1));
        rhi::BufferImageCopyRegion Region;
        Region.BufferOffset      = 0;
        Region.BufferRowLength   = 0;
        Region.BufferImageHeight = 0;
        Region.Image             = {rhi::EImageAspect::Color, 0, 1, 0, 1};
        Region.ImageOffset       = {static_cast<int32_t>(X), static_cast<int32_t>(Y), 0};
        Region.ImageExtent       = {W, H, 1};
        CommandList->copyBufferToImage(Staging, Reg.Texture->getImage(),
                                       std::span<rhi::BufferImageCopyRegion const>(&Region, 1));
        rhi::ImageBarrier ToRead{
            Reg.Texture->getImage(), rhi::EResourceState::CopyDst, rhi::EResourceState::ShaderReadOnly,
            {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
        CommandList->imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
        CommandList->end();
        auto Queue = Device->getQueue(rhi::ECommandQueueType::Graphics);
        if (!Queue) {
            return;
        }
        auto Fence = Device->createFence(false);
        std::array<std::shared_ptr<rhi::RCommandList>, 1> const Lists{ CommandList };
        rhi::QueueSubmitDescriptor Submit;
        Submit.CommandLists = Lists;
        Submit.Fence        = Fence;
        Queue->submit(Submit);
        (void)Fence->wait();
        Fence->reset();
        const_cast<RegisteredTexture&>(Reg).Uploaded = true;
    } catch (std::exception const& Error) {
        std::fprintf(stderr, "UIRenderer: UI 纹理上传失败: %s\n", Error.what());
    }
}

uint32_t UIRenderer::registerTexture(uint32_t Width, uint32_t Height,
                                     std::span<uint8_t const> Pixels) {
    if (!Device || Width == 0 || Height == 0 ||
        Pixels.size() < static_cast<size_t>(Width) * Height * 4) {
        return 0;
    }
    rhi::TextureDescriptor Desc;
    Desc.Image.Format       = rhi::EFormat::RGBA8_UNorm;
    Desc.Image.Dimension    = rhi::EImageDimension::Texture2D;
    Desc.Image.Width        = Width;
    Desc.Image.Height       = Height;
    Desc.Image.Depth        = 1;
    Desc.Image.MipLevels    = 1;
    Desc.Image.ArrayLayers  = 1;
    Desc.Image.Samples      = rhi::ESampleCount::Count1;
    Desc.Image.Usage        = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled) | rhi::EImageUsage_t::TransferDst;
    Desc.Image.SharingMode  = rhi::ESharingMode::Exclusive;
    Desc.Image.Tiling       = rhi::EImageTiling::Optimal;
    Desc.Image.MemoryUsage  = rhi::EMemoryUsage::GPUOnly;
    Desc.Sampler.MinFilter  = rhi::EFilterMode::Linear;
    Desc.Sampler.MagFilter  = rhi::EFilterMode::Linear;
    Desc.Sampler.MipFilter  = rhi::EFilterMode::Linear;
    Desc.Sampler.AddressU   = rhi::ESamplerAddressMode::ClampToEdge;
    Desc.Sampler.AddressV   = rhi::ESamplerAddressMode::ClampToEdge;
    Desc.Sampler.AddressW   = rhi::ESamplerAddressMode::ClampToEdge;
    Desc.DebugName          = "UI_RegisteredTexture";
    RegisteredTexture Reg;
    Reg.Texture = Device->createTexture(Desc);
    if (!Reg.Texture) {
        return 0;
    }
    Reg.View    = Reg.Texture->getImageView();
    Reg.Sampler = Reg.Texture->getSampler();
    Reg.Width   = Width;
    Reg.Height  = Height;
    Impl->Textures.push_back(std::move(Reg));
    uint32_t const Slot = static_cast<uint32_t>(Impl->Textures.size());
    Impl->ensureBindLayouts();
    if (Impl->TexLayout) {
        rhi::BindGroupDescriptor Set1Desc;
        Set1Desc.Layout = Impl->TexLayout;
        Set1Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::CombinedImageSamplerBinding{ Impl->Textures[Slot - 1].View,
                                                    Impl->Textures[Slot - 1].Sampler }});
        Set1Desc.DebugName = "UI_Set1_Tex";
        Impl->Textures[Slot - 1].Set1 = Device->createBindGroup(Set1Desc);
    }
    Impl->uploadPixels(Impl->Textures[Slot - 1], 0, 0, Width, Height, Pixels);
    return Slot;
}

void UIRenderer::updateTextureRegion(uint32_t Slot, uint32_t X, uint32_t Y, uint32_t Width,
                                     uint32_t Height, std::span<uint8_t const> Pixels) {
    if (Slot == 0 || Slot > Impl->Textures.size()) {
        return;
    }
    Impl->uploadPixels(Impl->Textures[Slot - 1], X, Y, Width, Height, Pixels);
}

void UIRenderer::unregisterTexture(uint32_t Slot) noexcept {
    if (Slot > 0 && Slot <= Impl->Textures.size()) {
        Impl->Textures[Slot - 1] = {};
    }
}

void UIRenderer::Impl::ensureBindLayouts()
{
    if (Layout) {
        // 布局已就绪: 仅补建可能缺失的白图 Set1 —— 纹理注册(createTexture)
        // 可能早于白图上传, 首次 ensureBindLayouts 时 WhiteView 为空导致
        // Set1 跳过创建, 后续调用必须能补上(否则 record 整体早退, 界面空白).
        if (!Set1 && TexLayout && WhiteView && WhiteSampler) {
            rhi::BindGroupDescriptor Set1Desc;
            Set1Desc.Layout = TexLayout;
            Set1Desc.Entries.push_back(rhi::BindGroupEntry{
                0, 0, rhi::CombinedImageSamplerBinding{WhiteView, WhiteSampler}});
            Set1Desc.DebugName = "UI_Set1";
            Set1 = Device->createBindGroup(Set1Desc);
        }
        return;
    }

    // Set0 = 视口 UBO(binding0, 顶点阶段可见)
    rhi::BindGroupLayoutDescriptor UboDesc;
    UboDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
        0, rhi::EDescriptorType::UniformBuffer, 1,
        infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex), {}});
    UboDesc.DebugName = "UI_Set0Layout";
    UboLayout = Device->createBindGroupLayout(UboDesc);
    // Set1 = 合成图像采样器(binding0, 像素阶段可见)
    rhi::BindGroupLayoutDescriptor TexDesc;
    TexDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
        0, rhi::EDescriptorType::CombinedImageSampler, 1,
        infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel), {}});
    TexDesc.DebugName = "UI_Set1Layout";
    TexLayout = Device->createBindGroupLayout(TexDesc);
    if (!UboLayout || !TexLayout) {
        return;
    }

    // 管线布局: [Set0 UBO, Set1 采样器] + push 32B(顶点+像素可见)
    rhi::PipelineLayoutDescriptor PipeDesc;
    PipeDesc.BindGroupLayouts = {UboLayout, TexLayout};
    PipeDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
        infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex) | rhi::EShaderStage_t::Pixel,
        0, sizeof(UiPushConstants)});
    PipeDesc.DebugName = "UI_PipelineLayout";
    Layout = Device->createPipelineLayout(PipeDesc);
    if (!Layout) {
        return;
    }

    // Set0 UBO(64B, CPUToGPU 持久映射)
    rhi::BufferDescriptor UboBuffer;
    UboBuffer.Size               = sizeof(UIViewportUniforms);
    UboBuffer.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
    UboBuffer.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
    UboBuffer.PersistentlyMapped = true;
    UboBuffer.DebugName          = "UI_ViewportUBO";
    Ubo = Device->createBuffer(UboBuffer);
    if (!Ubo) {
        return;
    }
    rhi::BindGroupDescriptor Set0Desc;
    Set0Desc.Layout  = UboLayout;
    Set0Desc.Entries.push_back(rhi::BindGroupEntry{
        0, 0, rhi::BufferBinding{Ubo, 0, sizeof(UIViewportUniforms)}});
    Set0Desc.DebugName = "UI_Set0";
    Set0 = Device->createBindGroup(Set0Desc);

    // Set1 = 白图(需要白图视图/采样器已就绪)
    if (WhiteView && WhiteSampler) {
        rhi::BindGroupDescriptor Set1Desc;
        Set1Desc.Layout = TexLayout;
        Set1Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::CombinedImageSamplerBinding{WhiteView, WhiteSampler}});
        Set1Desc.DebugName = "UI_Set1";
        Set1 = Device->createBindGroup(Set1Desc);
    }
}

std::shared_ptr<rhi::RPipeline> UIRenderer::Impl::ensurePipeline()
{
    // 签名格式必须来自真实渲染目标(record 写入的 BackbufferFormat);
    // 仍未写入(Undefined)说明调用时序错误 —— 直接失败, 不静默落到任何
    // 硬编码格式。
    if (TargetFormat == rhi::EFormat::Undefined) {
        return nullptr;
    }
    uint32_t const Key = static_cast<uint32_t>(TargetFormat);
    if (auto const It = Pipelines.find(Key); It != Pipelines.end()) {
        return It->second;
    }
    if (!Layout) {
        return nullptr;
    }
    std::shared_ptr<rhi::RShader> const Vertex = ShaderLib.get(*Device, shaders::UIRectShader, rhi::EShaderStage_t::Vertex);
    std::shared_ptr<rhi::RShader> const Pixel  = ShaderLib.get(*Device, shaders::UIRectShader, rhi::EShaderStage_t::Pixel);
    if (!Vertex || !Pixel) {
        return nullptr;
    }

    rhi::GraphicsPipelineDescriptor Desc;
    Desc.Layout                          = Layout;
    Desc.Rendering.ColorFormats[0]       = TargetFormat;
    Desc.Rendering.ColorAttachmentCount  = 1;
    Desc.Rendering.DepthFormat           = rhi::EFormat::Undefined; // 无深度
    Desc.Rendering.StencilFormat         = rhi::EFormat::Undefined;
    Desc.Rendering.Samples               = rhi::ESampleCount::Count1;
    Desc.Vertex                          = {Vertex, {}};
    Desc.Pixel                           = {Pixel, {}};
    // 顶点输入: Float2@0 位置 / Float2@8 UV / Float4@16 颜色, stride 32, PerVertex
    Desc.VertexInput.Buffers.push_back(rhi::VertexBufferLayout{0, sizeof(UIVertex), rhi::EVertexInputRate::PerVertex});
    Desc.VertexInput.Attributes.push_back(rhi::VertexAttribute{0, 0, 0, rhi::EVertexFormat::Float2});
    Desc.VertexInput.Attributes.push_back(rhi::VertexAttribute{1, 0, 8, rhi::EVertexFormat::Float2});
    Desc.VertexInput.Attributes.push_back(rhi::VertexAttribute{2, 0, 16, rhi::EVertexFormat::Float4});
    Desc.InputAssembly.Topology          = rhi::EPrimitiveTopology::TriangleList;
    Desc.Rasterizer.Cull                 = rhi::ECullMode::None; // 双面(UI 平面)
    // 深度/模板: 默认关闭(DepthTest=false)
    // 混合: 标准 alpha(直通 alpha 纹理, Src=SrcAlpha; 预乘模型需 Src=One 并预乘着色器输出).
    Desc.Blend.Attachments[0].Enable    = true;
    Desc.Blend.Attachments[0].Color     = {rhi::EBlendFactor::SrcAlpha, rhi::EBlendFactor::OneMinusSrcAlpha, rhi::EBlendOp::Add};
    Desc.Blend.Attachments[0].Alpha     = {rhi::EBlendFactor::One, rhi::EBlendFactor::OneMinusSrcAlpha, rhi::EBlendOp::Add};
    Desc.Blend.Attachments[0].WriteMask = infra::Flags<rhi::EColorWriteMask_t>(rhi::EColorWriteMask_t::All);
    // DynamicStates 默认已含 Viewport|Scissor(record 内动态设置)
    Desc.DebugName = "UI_RectPipeline";

    std::shared_ptr<rhi::RPipeline> Pipeline = Device->createGraphicsPipeline(Desc);
    if (Pipeline) {
        Pipelines.emplace(Key, Pipeline);
    }
    return Pipeline;
}

} // namespace pictor::mirfak::ui
