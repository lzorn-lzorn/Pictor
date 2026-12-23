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
// 线程模型(W4 修订, 修复 P0-1/P0-2/P1-5/P1-6):
//   * 主线程(游戏线程)只调用 registerTexture / updateTextureRegion /
//     unregisterTexture —— 三者仅把命令 + 像素副本投递进互斥保护的队列,
//     不触碰任何设备资源、不分配槽位表内存以外的任何 GPU 对象。
//   * 渲染线程帧首调用 drainTextureCommands(CommandList)(渲染通道外):
//     消费命令队列(创建/销毁纹理、建 Set1、录制 staging 上传)、懒建布局与
//     白图。槽位表 Textures / 布局 / 管线 / 几何缓冲全部只被渲染线程访问。
//   * prepare/record 亦只在渲染线程执行(SceneRenderGraph::build 与 UI Pass
//     录制回调), 与 drain 同线程串行, 无共享写。
//   * 纹理槽位回收: unregisterTexture 被渲染线程消费后槽位进入 FreeSlots,
//     registerTexture 优先复用(修复槽位单调增长 P1-6)。
//
// 槽位 ring(P0-3): VB/IB/视口 UBO/Set0/纹理上传 staging 均按构造参数
//   FrameSlots 做每槽位独立缓冲。槽位 fence 退休(RhiSystem::beginFrame
//   等待)后下一轮同槽位帧才覆写, 在途帧永不会读到半覆盖数据。
//
// 资源策略(懒建收敛到渲染线程 drain/record):
//   白图    1x1 RGBA8, 首次 drain 时经本帧命令列表上传(Undefined→CopyDst
//           →ShaderReadOnly), 不再独立提交 + fence 等待;
//   管线    ui_rect 着色器 + 渲染签名(颜色格式 = 目标格式, 无深度, 1x MSAA),
//           标准 alpha 混合(One / OneMinusSrcAlpha), 顶点输入 3 属性
//           (Float2@0 位置 / Float2@8 UV / Float4@16 颜色, stride 32);
//   Set0   每槽位 64B 视口 UBO(正交投影, CPUToGPU 持久映射)+ 对应绑定组;
//   Set1   白图合成采样器(布局就绪后一次建好), 注册纹理每槽位一张;
//   push    32B 每命令参数(圆角/纹理开关/AA 宽度/矩形)。
//
// 渲染目标格式: record() 的 BackbufferFormat 参数(SceneRenderGraph 以
//   View.BackbufferFormat 传入真实目标格式)即管线签名格式 —— 实时 = 交换链
//   BGRA8_sRGB, 离线 = OfflineSession 设置格式(RGBA8_UNorm / RGBA32_Float)。
//   管线在 ensurePipeline 按格式缓存, 无任何硬编码格式假设。

#include <mirfak/ui/UIRenderer.hpp>

#include <mirfak/shaders/ShaderLibrary.hpp>
#include <mirfak/shaders/ShaderManifest.hpp> // UIRectShader 注册表键
#include <mirfak/ui/UIShaderLayout.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pictor::mirfak::ui {

namespace {

    /** @brief UIVertex 内存布局契约(与管线顶点输入一致)。 */
    static_assert(sizeof(UIVertex) == 32, "UIVertex 必须为 32 字节");
    static_assert(offsetof(UIVertex, U) == 8, "UV 偏移必须为 8");
    static_assert(offsetof(UIVertex, R) == 16, "颜色偏移必须为 16");

    /** @brief 白图像素(不透明白)。 */
    inline constexpr uint8_t WhitePixel[4]{255, 255, 255, 255};

    /** @brief staging 分配失效哨兵。 */
    inline constexpr uint64_t InvalidStagingOffset = ~0ull;

} // namespace

// 纹理槽位表条目(仅渲染线程访问; 主线程经命令队列交互).
// Pixels 保留最近一次全量像素副本(含后续子矩形更新), 供设备失效后
// invalidateDeviceResources → drain 重建上传。
struct RegisteredTexture {
    std::shared_ptr<rhi::RTexture> Texture;
    std::shared_ptr<rhi::RImageView> View;
    std::shared_ptr<rhi::RSampler> Sampler;
    std::shared_ptr<rhi::RBindGroup> Set1;
    uint32_t Width{0};
    uint32_t Height{0};
    std::vector<uint8_t> Pixels;
    bool Uploaded{false};
};

// 主线程 → 渲染线程纹理命令(W2/W5 同款单生产者单消费者通道, 互斥保护)。
struct TextureCommand {
    enum class Kind : uint8_t { Create, Update, Destroy };

    Kind     Kind{Kind::Create};
    uint32_t Slot{0};               // Create: 主线程分配的槽位; Update/Destroy: 目标槽位
    uint32_t X{0}, Y{0}, W{0}, H{0}; // Create: W/H = 纹理尺寸; Update: 子矩形
    std::vector<uint8_t> Pixels;    // Create: 整张 RGBA8; Update: 子矩形像素
};

struct UIRenderer::Impl
{
    rhi::RDevice* Device{nullptr};
    shaders::ShaderLibrary ShaderLib; // 模块缓存(与 RenderBackend 各自独立)

    uint32_t FrameSlots{2};
    uint32_t ActiveSlot{0};           // 渲染线程: setFrameSlot 写入, prepare/record/drain 读取

    // ---- 几何槽位 ring(P0-3): 每槽位独立 VB/IB/UBO/Set0, fence 退休后覆写 ----
    // 复用判定按槽位记账: Changed=false 只保证数据与"上一帧"相同, 而上一帧
    // 可能上传进了另一个槽位 —— 用数据纪元(DataEpoch, 有列表 Changed 即+1)
    // 校验本槽位缓冲内容是否仍等于当前数据。
    struct GeometrySlot
    {
        std::shared_ptr<rhi::RBuffer> VB, IB, Ubo;
        rhi::DeviceSizeType VBCapacity{0}, IBCapacity{0};
        std::shared_ptr<rhi::RBindGroup> Set0;
        std::vector<size_t> ListVertexCounts;   // 本槽位上次上传的逐列表尺寸序列
        std::vector<size_t> ListIndexCounts;
        uint64_t UploadedDataEpoch{~0ull};      // 上传时数据纪元(~0 = 从未上传)
    };
    std::vector<GeometrySlot> Geometry;
    uint64_t DataEpoch{0};          // 有列表 Changed=true 的 prepare 递增(渲染线程)

    // ---- 纹理上传 staging 槽位 ring(drain 帧首重置游标, 槽位隔离) ----
    struct StagingSlot
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        uint64_t Capacity{0};
        uint64_t Cursor{0};
    };
    std::vector<StagingSlot> Staging;

    // ---- 已上传的绘制命令元数据(渲染线程: prepare 写, record 消费) ----
    std::vector<UIDrawCommand> Commands;
    std::vector<Rect> CommandRects; // 命令矩形(由顶点区间推导, 供 push constants;
                                    // Width<0 = 畸形批次哨兵, record 退化为全逻辑矩形)
    size_t VertexCount{0}, IndexCount{0};

    // ---- 纹理槽位表(仅渲染线程)与跨线程命令队列 ----
    std::vector<RegisteredTexture> Textures;
    uint32_t BoundTextureSlot{0};   // record() 内当前绑定的 Set1 槽位

    std::mutex                 QueueMutex;      // 保护 PendingCommands/FreeSlots/NextSlot
    std::vector<TextureCommand> PendingCommands; // 主线程 push; drain swap 消费
    std::vector<uint32_t>       FreeSlots;       // 渲染线程归还; 主线程取用
    uint32_t                    NextSlot{1};     // 1-based 单调分配(锁内)
    std::vector<uint32_t>       CreatedThisFrame; // 本帧新建纹理槽位(录制异常回滚用)
    // 评审修复: 本帧被子矩形更新过的既有纹理槽位 —— 录制异常时区域更新
    // 随列表作废, GPU 上该区域永久陈旧(此前无任何回滚), 标记待整张重传。
    std::vector<uint32_t>       UpdatedThisFrame;
    // 评审修复: drain 的纹理命令消费批提升为成员(渲染线程独占)—— 此前每帧
    // 新建 vector, 稳态反复分配; 成员 clear 复用, 异常回插路径不变。
    std::vector<TextureCommand> Batch;

    // ---- 白图(1x1)与 staging ----
    std::shared_ptr<rhi::RTexture> WhiteTexture;
    std::shared_ptr<rhi::RImageView> WhiteView;
    std::shared_ptr<rhi::RSampler> WhiteSampler;
    std::shared_ptr<rhi::RBuffer> WhiteStaging;
    bool WhiteReady{false};
    bool WhiteUploadedThisFrame{false};   // 本帧是否执行了白图上传(异常回滚用)

    // ---- 布局 / 绑定(仅渲染线程写) ----
    std::shared_ptr<rhi::RBindGroupLayout> UboLayout, TexLayout;
    std::shared_ptr<rhi::RPipelineLayout> Layout;
    std::shared_ptr<rhi::RBindGroup> Set1; // 白图 Set1

    // ---- 管线缓存(按渲染目标格式; key = static_cast<uint32_t>(格式)) ----
    std::unordered_map<uint32_t, std::shared_ptr<rhi::RPipeline>> Pipelines;

    // 目标格式: 由 record() 每帧以真实渲染目标格式写入(实时 = 交换链
    // BGRA8_sRGB, 离线 = OfflineSession 设置格式如 RGBA8_UNorm);
    // 未写入前为 Undefined —— ensurePipeline 拒绝以 Undefined 建管线,
    // 不留任何硬编码格式兜底。
    rhi::EFormat TargetFormat{rhi::EFormat::Undefined};

    explicit Impl(rhi::RDevice& InDevice, uint32_t InFrameSlots)
        : Device(&InDevice)
        , FrameSlots(std::max(1u, InFrameSlots))
    {
        Geometry.resize(FrameSlots);
        Staging.resize(FrameSlots);
    }

    // ---- 渲染线程内部 ----
    void ensureBindLayouts();
    [[nodiscard]] std::shared_ptr<rhi::RPipeline> ensurePipeline();
    void drain(rhi::RCommandList& CommandList) noexcept;

    /** @brief UI 纹理统一描述符(评审修复: createTexture/白图两处重复收敛)。 */
    [[nodiscard]] rhi::TextureDescriptor makeUiTextureDescriptor(uint32_t Width, uint32_t Height,
                                                                 std::string_view DebugName) const;
    [[nodiscard]] bool createTexture(RegisteredTexture& Reg);
    void buildSet1(RegisteredTexture& Reg);
    /** @brief 把像素拷进 ActiveSlot staging, 返回区间偏移(失败 = InvalidStagingOffset)。 */
    [[nodiscard]] uint64_t stagePixels(std::span<uint8_t const> Pixels);
    /** @brief 录制 staging → 纹理子矩形上传(屏障 + copy; 更新 Uploaded)。
     *  @param RowLength 载荷行宽(字节); 0 = 紧密排列(行宽 == W)。子矩形更新
     *                   被钳制时必须传载荷原始行宽(评审修复)。 */
    void recordImageUpload(rhi::RCommandList& CommandList, RegisteredTexture& Reg,
                           uint32_t X, uint32_t Y, uint32_t W, uint32_t H,
                           std::span<uint8_t const> Pixels, uint32_t RowLength = 0);
    /** @brief 白图懒建 + 经本帧命令列表上传(渲染通道外调用)。 */
    void ensureWhiteTexture(rhi::RCommandList& CommandList);
    /** @brief 当前槽位 Set0(视口 UBO + 绑定组)懒建。 */
    void ensureSet0();
};

// ============================================================================

UIRenderer::UIRenderer(rhi::RDevice& InDevice, uint32_t FrameSlots)
    // 注: 成员名 Impl 与嵌套类型 Impl 同名, 模板实参需用 elaborated-type-specifier
    : Impl(std::make_unique<struct UIRenderer::Impl>(InDevice, FrameSlots))
    , Device(&InDevice)
{
}

UIRenderer::~UIRenderer()
{
    // 后向指针置空(Impl 持有真实设备引用; 同时满足头文件 Device 成员的使用)
    Device = nullptr;
}

uint32_t UIRenderer::frameSlots() const noexcept
{
    return Impl->FrameSlots;
}

void UIRenderer::setFrameSlot(uint32_t SlotIndex) noexcept
{
    // 评审修复: 越界钳制到末槽并告警 —— 取模静默包装会让越界帧把数据写进
    // 错误槽位(槽位 ring 隔离被破坏, 在途帧读到半覆盖缓冲)。
    if (SlotIndex >= Impl->FrameSlots) {
        std::fprintf(stderr, "UIRenderer: setFrameSlot(%u) 越界(槽位数 %u), 钳制到末槽\n",
                     SlotIndex, Impl->FrameSlots);
    }
    // FrameSlots 构造时已保证 ≥ 1。
    Impl->ActiveSlot = std::min(SlotIndex, Impl->FrameSlots - 1);
}

void UIRenderer::drainTextureCommands(rhi::RCommandList& CommandList) noexcept
{
    Impl->drain(CommandList);
}

void UIRenderer::onFrameRecordingReset() noexcept
{
    // 本帧命令列表被整体 reset(drain 录制的上传/屏障未在 GPU 执行): 回滚
    // 本帧新建纹理与白图的"已上传"状态。新建纹理在 GPU 上仍是 Undefined,
    // 下一帧 drain 按 Undefined 重新上传; 既有纹理(此前成功上传)维持
    // ShaderReadOnly 不受影响。
    for (uint32_t Slot : Impl->CreatedThisFrame) {
        if (Slot > 0 && Slot <= Impl->Textures.size()) {
            Impl->Textures[Slot - 1].Uploaded = false;
        }
    }
    Impl->CreatedThisFrame.clear();
    // 评审修复: 本帧区域更新已作废 → 置 !Uploaded, 下一帧 drain 的"有像素
    // 未上传"清扫整张重传, 消除 GPU 陈旧区域。
    for (uint32_t Slot : Impl->UpdatedThisFrame) {
        if (Slot > 0 && Slot <= Impl->Textures.size()) {
            Impl->Textures[Slot - 1].Uploaded = false;
        }
    }
    Impl->UpdatedThisFrame.clear();
    // 白图仅在其上传帧(WhiteUploadedThisFrame)回滚; 此前已成功的上传不受影响。
    if (Impl->WhiteUploadedThisFrame) {
        Impl->WhiteReady = false;
        Impl->WhiteUploadedThisFrame = false;
    }
}

// ============================================================================
// 主线程 API: 只投递命令, 不触碰设备资源(P0-1/P1-6)
// ============================================================================

uint32_t UIRenderer::registerTexture(uint32_t Width, uint32_t Height,
                                     std::span<uint8_t const> Pixels)
{
    if (!Device || Width == 0 || Height == 0 ||
        Pixels.size() < static_cast<size_t>(Width) * Height * 4) {
        return 0;
    }
    TextureCommand Cmd;
    Cmd.Kind = TextureCommand::Kind::Create;
    Cmd.W    = Width;
    Cmd.H    = Height;
    Cmd.Pixels.assign(Pixels.data(), Pixels.data() + static_cast<size_t>(Width) * Height * 4);

    std::lock_guard Lock(Impl->QueueMutex);
    if (!Impl->FreeSlots.empty()) {
        Cmd.Slot = Impl->FreeSlots.back();   // 槽位回收复用(P1-6)
        Impl->FreeSlots.pop_back();
    } else {
        Cmd.Slot = Impl->NextSlot++;
    }
    Impl->PendingCommands.push_back(std::move(Cmd));
    return Cmd.Slot;
}

void UIRenderer::updateTextureRegion(uint32_t Slot, uint32_t X, uint32_t Y, uint32_t Width,
                                     uint32_t Height, std::span<uint8_t const> Pixels)
{
    if (Slot == 0 || Width == 0 || Height == 0 ||
        Pixels.size() < static_cast<size_t>(Width) * Height * 4) {
        return;
    }
    TextureCommand Cmd;
    Cmd.Kind = TextureCommand::Kind::Update;
    Cmd.Slot = Slot;
    Cmd.X = X;
    Cmd.Y = Y;
    Cmd.W = Width;
    Cmd.H = Height;
    Cmd.Pixels.assign(Pixels.data(), Pixels.data() + static_cast<size_t>(Width) * Height * 4);
    std::lock_guard Lock(Impl->QueueMutex);
    Impl->PendingCommands.push_back(std::move(Cmd));
}

void UIRenderer::unregisterTexture(uint32_t Slot) noexcept
{
    if (Slot == 0) {
        return;
    }
    TextureCommand Cmd;
    Cmd.Kind = TextureCommand::Kind::Destroy;
    Cmd.Slot = Slot;
    try {
        std::lock_guard Lock(Impl->QueueMutex);
        Impl->PendingCommands.push_back(std::move(Cmd));
    } catch (...) {
        // noexcept: 队列分配失败仅丢弃销毁命令(关闭路径), 设备销毁会兜底。
    }
}

// ============================================================================
// 渲染线程: prepare / record
// ============================================================================

bool UIRenderer::prepare(std::span<UIDrawList const> Lists, bool ReuseBuffers)
{
    Impl::GeometrySlot& G = Impl->Geometry[Impl->ActiveSlot];

    // ---- 0) 校验预扫描(评审修复: UIDrawList::validate() 此前无调用方 ——
    //        畸形列表(索引不成三角形/命令区间不连续/顶点索引越界)上传与
    //        录制会越界读, 不可静默通过; 失败列表记日志并整体跳过)。----
    std::vector<bool> Invalid(Lists.size(), false);
    for (size_t I = 0; I < Lists.size(); ++I) {
        if (!Lists[I].Commands.empty() && !Lists[I].validate()) {
            Invalid[I] = true;
            std::fprintf(stderr,
                         "UIRenderer: 绘制列表 %zu validate() 失败(命令/顶点/索引区间不合法), "
                         "跳过该列表\n", I);
        }
    }

    // ---- 1) 预扫描: 总尺寸与活跃列表数(空/校验失败的列表不参与合并) ----
    uint64_t TotalVertices = 0;
    uint64_t TotalIndices  = 0;
    size_t   ActiveCount   = 0;
    for (size_t I = 0; I < Lists.size(); ++I) {
        if (Invalid[I] || Lists[I].Commands.empty()) {
            continue;   // 无命令/校验失败的列表不贡献顶点/索引, 直接跳过
        }
        ++ActiveCount;
        TotalVertices += Lists[I].Vertices.size();
        TotalIndices  += Lists[I].Indices.size();
    }
    if (ActiveCount == 0) {
        return false;
    }

    // ---- 2) 复用判定(保留模式, 按槽位记账): ReuseBuffers && 本帧全部列表
    //        未变更 && 本槽位缓冲的内容纪元 == 当前数据纪元 && 列表组成与
    //        逐列表尺寸序列同本槽位上次上传 && 容量足够。组成检查严格于
    //        "总尺寸相符"(列表增删/重排但总量相同也重建), 确保复用永不错位。
    //        纪元校验消除 ring 下"上一帧上传进另一槽位"的陈旧内容误用。----
    bool AnyChanged = false;
    for (size_t I = 0; I < Lists.size(); ++I) {
        if (!Invalid[I] && Lists[I].Changed) {
            AnyChanged = true;
            break;
        }
    }
    bool Reuse = ReuseBuffers && !AnyChanged && G.UploadedDataEpoch == Impl->DataEpoch;
    if (Reuse && ActiveCount != G.ListVertexCounts.size()) {
        Reuse = false;
    }
    if (Reuse) {
        size_t Slot = 0;
        for (size_t I = 0; I < Lists.size(); ++I) {
            if (Invalid[I] || Lists[I].Commands.empty()) {
                continue;
            }
            if (Lists[I].Vertices.size() != G.ListVertexCounts[Slot]
                || Lists[I].Indices.size() != G.ListIndexCounts[Slot]) {
                Reuse = false;
                break;
            }
            ++Slot;
        }
    }
    uint64_t const VNeed = TotalVertices * sizeof(UIVertex);
    uint64_t const INeed = TotalIndices * sizeof(uint32_t);
    if (Reuse && (VNeed > G.VBCapacity || INeed > G.IBCapacity)) {
        Reuse = false;
    }

    if (!Reuse) {
        // ---- 3) 容量按总尺寸倍增(每槽位独立缓冲; 旧缓冲 reset 交还设备,
        //        同槽位上一帧 fence 已退休, 覆写安全 —— P0-3) ----
        if (G.VBCapacity < VNeed) {
            uint64_t const NewCap = std::max<uint64_t>(G.VBCapacity * 2, VNeed);
            rhi::BufferDescriptor Desc;
            Desc.Size               = NewCap;
            Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Vertex);
            Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName          = "UI_VertexBuffer";
            G.VB = Impl->Device->createBuffer(Desc);
            if (!G.VB) {
                return false;
            }
            G.VBCapacity = NewCap;
        }
        if (G.IBCapacity < INeed) {
            uint64_t const NewCap = std::max<uint64_t>(G.IBCapacity * 2, INeed);
            rhi::BufferDescriptor Desc;
            Desc.Size               = NewCap;
            Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Index);
            Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName          = "UI_IndexBuffer";
            G.IB = Impl->Device->createBuffer(Desc);
            if (!G.IB) {
                return false;
            }
            G.IBCapacity = NewCap;
        }

        // ---- 4) 上传: 各列表按序紧密拼接进本槽位 VB/IB(单次映射)。
        //        评审修复: 合并后索引值必须按本列表在合并 VB 中的顶点基偏移
        //        重写 —— UIDrawList 的索引是列表内绝对索引(PushRect 生成),
        //        原样拼接会使第 2 张起的列表采样到前一张列表的顶点(整批
        //        错位乱画, 且无任何校验层告警)。
        if (VNeed > 0) {
            void* Mapped = G.VB->map();
            if (!Mapped) {
                return false;
            }
            uint64_t VertexOffset = 0;
            for (size_t ListIndex = 0; ListIndex < Lists.size(); ++ListIndex) {
                UIDrawList const& List = Lists[ListIndex];
                if (Invalid[ListIndex] || List.Commands.empty()) {
                    continue;
                }
                uint64_t const Bytes = uint64_t(List.Vertices.size()) * sizeof(UIVertex);
                if (Bytes > 0) {
                    std::memcpy(static_cast<std::byte*>(Mapped) + VertexOffset, List.Vertices.data(), Bytes);
                }
                VertexOffset += Bytes;
            }
            G.VB->unmap();
        }
        if (INeed > 0) {
            void* Mapped = G.IB->map();
            if (!Mapped) {
                return false;
            }
            uint64_t IndexOffset = 0;
            uint32_t VertexBase = 0;   // 与 VB 循环同口径(顶点计数基)
            for (size_t ListIndex = 0; ListIndex < Lists.size(); ++ListIndex) {
                UIDrawList const& List = Lists[ListIndex];
                if (Invalid[ListIndex] || List.Commands.empty()) {
                    continue;
                }
                if (!List.Indices.empty()) {
                    uint64_t const Bytes = uint64_t(List.Indices.size()) * sizeof(uint32_t);
                    if (VertexBase == 0) {
                        std::memcpy(static_cast<std::byte*>(Mapped) + IndexOffset, List.Indices.data(), Bytes);
                    } else {
                        auto* Out = reinterpret_cast<uint32_t*>(static_cast<std::byte*>(Mapped) + IndexOffset);
                        for (size_t I = 0; I < List.Indices.size(); ++I) {
                            Out[I] = List.Indices[I] + VertexBase;
                        }
                    }
                    IndexOffset += Bytes;
                }
                VertexBase += static_cast<uint32_t>(List.Vertices.size());
            }
            G.IB->unmap();
        }
    }

    // ---- 5) 命令元数据合并(复用与重建路径都执行, record 依赖): 每条命令
    //        加本列表基偏移; 命令矩形用偏移前的源区间从源列表顶点推导。
    //        畸形批次(VertexCount==0 / 区间越界)记 Width<0 哨兵, record 退化
    //        为全逻辑矩形, 避免 {0,0,0,0} 除原点外全 discard 的整命令消失
    //        (P1-3)。 ----
    Impl->Commands.clear();
    Impl->CommandRects.clear();
    size_t CommandTotal = 0;
    for (size_t ListIndex = 0; ListIndex < Lists.size(); ++ListIndex) {
        if (!Invalid[ListIndex] && !Lists[ListIndex].Commands.empty()) {
            CommandTotal += Lists[ListIndex].Commands.size();
        }
    }
    Impl->Commands.reserve(CommandTotal);
    Impl->CommandRects.reserve(CommandTotal);

    uint32_t VertexBase = 0;   // 本列表在合并 VB 中的顶点基偏移
    uint32_t IndexBase  = 0;   // 本列表在合并 IB 中的索引基偏移
    for (size_t ListIndex = 0; ListIndex < Lists.size(); ++ListIndex) {
        UIDrawList const& List = Lists[ListIndex];
        if (Invalid[ListIndex] || List.Commands.empty()) {
            continue;
        }
        for (UIDrawCommand const& Command : List.Commands) {
            UIDrawCommand Merged = Command;
            Merged.FirstVertex += VertexBase;
            Merged.FirstIndex  += IndexBase;
            Impl->Commands.push_back(Merged);

            Rect CommandBounds{-1.0f, -1.0f, -1.0f, -1.0f};   // 畸形哨兵 → record 退化全矩形
            if (Command.VertexCount > 0
                && uint64_t(Command.FirstVertex) + Command.VertexCount <= List.Vertices.size()) {
                // AABB 仅取本批次顶点区间(不跨批次混入无关几何; P1-3)。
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

    // ---- 6) 帧末状态: 总计数 + 本槽位逐列表尺寸序列与数据纪元(供下帧
    //        同槽位复用校验; ring 下按槽位记账, 见 GeometrySlot 注释) ----
    // 注: Changed 标志只读不写(跨线程归属契约见 UI.hpp —— 生产端每帧重写
    // 原件, 渲染线程只读帧包副本; 旧"调用方清 Changed"约定作废)。
    Impl->VertexCount = TotalVertices;
    Impl->IndexCount  = TotalIndices;
    if (!Reuse) {
        G.ListVertexCounts.clear();
        G.ListIndexCounts.clear();
        G.ListVertexCounts.reserve(ActiveCount);
        G.ListIndexCounts.reserve(ActiveCount);
        for (size_t ListIndex = 0; ListIndex < Lists.size(); ++ListIndex) {
            if (Invalid[ListIndex] || Lists[ListIndex].Commands.empty()) {
                continue;
            }
            G.ListVertexCounts.push_back(Lists[ListIndex].Vertices.size());
            G.ListIndexCounts.push_back(Lists[ListIndex].Indices.size());
        }
        if (AnyChanged) {
            ++Impl->DataEpoch;   // 数据实际变更: 其余槽位的旧缓冲内容立即失效
        }
        G.UploadedDataEpoch = Impl->DataEpoch;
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
    // 评审修复: 零尺寸视口(宽/高 0)无像素可绘 —— 与空内容早退并列, 避免
    // 0 尺寸视口/投影进入后端(校验层拒绝或静默不画)。
    if (Width == 0 || Height == 0) {
        return;
    }
    Impl->TargetFormat = BackbufferFormat;   // 管线签名 = 真实渲染目标格式(实时/离线一致)

    // 布局/管线懒建兜底(渲染线程; drain 已提前建好, 此处幂等)。布局创建已从
    // 主线程 registerTexture 收敛到渲染线程(P0-2); 失败仅跳过本帧 UI 绘制,
    // 不影响 RDG 其余 pass(不再因半初始化共享指针整体早退)。
    Impl->ensureBindLayouts();
    Impl->ensureSet0();
    std::shared_ptr<rhi::RPipeline> const Pipeline = Impl->ensurePipeline();
    if (!Impl->WhiteReady || !Impl->Layout || !Impl->Set1 || !Pipeline) {
        return;
    }
    Impl::GeometrySlot& G = Impl->Geometry[Impl->ActiveSlot];
    if (!G.VB || !G.IB || !G.Ubo || !G.Set0) {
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
    void* Mapped = G.Ubo->map();
    if (Mapped) {
        std::memcpy(Mapped, &Uniforms, sizeof(Uniforms));
        G.Ubo->unmap();
    }

    // ---- 管线/绑定(视口为动态状态, 每次录制显式设置) ----
    rhi::Viewport const Viewport{0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height), 0.0f, 1.0f};
    CommandList.setViewports(std::span<rhi::Viewport const>(&Viewport, 1));

    CommandList.bindPipeline(Pipeline);
    std::shared_ptr<rhi::RBindGroup> const Groups[2]{G.Set0, Impl->Set1};
    CommandList.bindBindGroups(Impl->Layout, 0, Groups, {});
    rhi::VertexBufferBinding const VertexBinding{G.VB, 0};
    CommandList.bindVertexBuffers(0, std::span<rhi::VertexBufferBinding const>(&VertexBinding, 1));
    CommandList.bindIndexBuffer(G.IB, 0, rhi::EIndexFormat::UInt32);

    // ---- 逐命令: scissor + push constants + drawIndexed ----
    rhi::RenderArea const FullScreen{0, 0, Width, Height};
    Rect const FullLogicalRect{0.0f, 0.0f, LW, LH};   // 畸形批次退化矩形(P1-3)
    Impl->BoundTextureSlot = 0;
    for (size_t I = 0; I < Impl->Commands.size(); ++I) {
        UIDrawCommand const& Command = Impl->Commands[I];
        Rect const& CmdRect = (Impl->CommandRects[I].Width >= 0.0f)
                                  ? Impl->CommandRects[I]
                                  : FullLogicalRect;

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

        // 纹理槽位切换 → 重绑 Set1(白图兜底). 槽位表为渲染线程私有(drain
        // 帧首消费命令后稳定), record 直接读 —— P0-1 已消除跨线程竞争。
        if (Command.TextureSlot != Impl->BoundTextureSlot) {
            std::shared_ptr<rhi::RBindGroup> TexSet = Impl->Set1;
            if (Command.TextureSlot > 0 && Command.TextureSlot <= Impl->Textures.size()) {
                RegisteredTexture& Reg = Impl->Textures[Command.TextureSlot - 1];
                // 管线失效后懒重建纹理 Set1(纹理/视图/采样器资源保留;
                // invalidatePipelines 已清 Set1 —— 否则永久回落白图)。
                if (Reg.Uploaded && !Reg.Set1) {
                    Impl->buildSet1(Reg);
                }
                if (Reg.Set1 && Reg.Uploaded) {
                    TexSet = Reg.Set1;
                }
            }
            if (TexSet) {
                std::shared_ptr<rhi::RBindGroup> const TexGroups[2]{ G.Set0, TexSet };
                CommandList.bindBindGroups(Impl->Layout, 0, TexGroups, {});
                Impl->BoundTextureSlot = Command.TextureSlot;
            }
        }

        // 裁剪矩形: 命令里的 Clip 与顶点同为逻辑坐标 → 按 像素/逻辑 比例缩放到
        // 像素后 clamp 到目标(DPI=1 时比例 1, 与原行为一致); 无裁剪 → 全屏.
        // floor/ceil 取整: 左右上下边含部分覆盖像素, 消除 int32 截断导致的
        // 右/下边 1px 丢失(P1-2)。
        rhi::RenderArea Area = FullScreen;
        if (Command.Clip) {
            float const ScaleX = LW > 0.0f ? static_cast<float>(Width) / LW : 1.0f;
            float const ScaleY = LH > 0.0f ? static_cast<float>(Height) / LH : 1.0f;
            float const Left   = std::clamp(Command.Clip->X * ScaleX, 0.0f, static_cast<float>(Width));
            float const Top    = std::clamp(Command.Clip->Y * ScaleY, 0.0f, static_cast<float>(Height));
            float const Right  = std::clamp(Command.Clip->right() * ScaleX, 0.0f, static_cast<float>(Width));
            float const Bottom = std::clamp(Command.Clip->bottom() * ScaleY, 0.0f, static_cast<float>(Height));
            int32_t const X0 = static_cast<int32_t>(std::floor(Left));
            int32_t const Y0 = static_cast<int32_t>(std::floor(Top));
            int32_t const X1 = static_cast<int32_t>(std::ceil(Right));
            int32_t const Y1 = static_cast<int32_t>(std::ceil(Bottom));
            Area = rhi::RenderArea{X0, Y0,
                                   static_cast<uint32_t>(std::max(0, X1 - X0)),
                                   static_cast<uint32_t>(std::max(0, Y1 - Y0))};
        }
        CommandList.setScissors(std::span<rhi::RenderArea const>(&Area, 1));

        UIPushConstants Push{};
        // AA 宽度: 圆角半径 > 0 才启用 1px 抗锯齿带; 直边矩形(半径 0)关闭 AA,
        // 消除 AABB 边缘被 smoothstep 误淡化的 1px 淡化带(P1-3; 着色器侧
        // 亦按半径判断, 双保险)。
        Push.Params = {Command.CornerRadius, Command.Textured ? 1.0f : 0.0f,
                       Command.CornerRadius > 0.0f ? 1.0f : 0.0f, 0.0f};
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
    Impl->Set1.reset();
    Impl->Layout.reset();
    Impl->UboLayout.reset();
    Impl->TexLayout.reset();
    for (Impl::GeometrySlot& G : Impl->Geometry) {
        G.VB.reset();
        G.IB.reset();
        G.Ubo.reset();
        G.Set0.reset();
        G.VBCapacity = 0;
        G.IBCapacity = 0;
        G.ListVertexCounts.clear();
        G.ListIndexCounts.clear();
        G.UploadedDataEpoch = ~0ull;   // 从未上传 → 重建后必重新上传
    }
    Impl->DataEpoch = 0;
    for (Impl::StagingSlot& S : Impl->Staging) {
        S.Buffer.reset();
        S.Mapped = nullptr;
        S.Capacity = 0;
        S.Cursor = 0;
    }
    // 纹理槽位: 释放 GPU 对象, 保留像素副本与尺寸 —— 下一帧 drain 检测到
    // "有像素无纹理"即重建并整张上传(设备失效恢复路径)。
    for (RegisteredTexture& T : Impl->Textures) {
        T.Texture.reset();
        T.View.reset();
        T.Sampler.reset();
        T.Set1.reset();
        T.Uploaded = false;
    }
    Impl->Commands.clear();
    Impl->CommandRects.clear();
    Impl->VertexCount = 0;
    Impl->IndexCount  = 0;
    Impl->TargetFormat = rhi::EFormat::Undefined;
    // 主线程命令队列与槽位分配器不动(仍可能有投递)。
}

void UIRenderer::invalidatePipelines() noexcept
{
    // 着色器热重载管线失效接线(core 侧在热重载后调用; 渲染线程, 与
    // prepare/record/drain 串行)。仅重置管线与其依赖的布局/绑定组缓存:
    //   Pipelines(按格式的管线缓存)、Layout/UboLayout/TexLayout、各槽位 Set0、
    //   白图 Set1、注册纹理 Set1。
    // 不清空几何与资源缓存 —— VB/IB/视口 UBO(每槽位)、白图/白图 staging、
    // 注册纹理(像素副本/视图/采样器)保留, 下帧复用。懒重建路径:
    //   ensureBindLayouts(重建布局+白图 Set1)→ ensureSet0(重建槽位 Set0)→
    //   ensurePipeline(经 ShaderLib 取热重载后的新模块重建管线)→ record 内
    //   纹理 Set1 懒重建(buildSet1)。
    Impl->Pipelines.clear();
    Impl->Layout.reset();
    Impl->UboLayout.reset();
    Impl->TexLayout.reset();
    for (Impl::GeometrySlot& G : Impl->Geometry) {
        G.Set0.reset();   // Set0 依赖 UboLayout; VB/IB/Ubo 保留
    }
    Impl->Set1.reset();   // 白图 Set1 依赖 TexLayout; 白图资源保留
    for (RegisteredTexture& T : Impl->Textures) {
        T.Set1.reset();   // 纹理 Set1 依赖 TexLayout; 纹理资源保留
    }
}

// ============================================================================
// Impl 内部: 渲染线程独占(帧首 drain 与 record 懒建)
// ============================================================================

void UIRenderer::Impl::drain(rhi::RCommandList& CommandList) noexcept
{
    // 帧首消费: 本槽位 fence 已退休(RhiSystem::beginFrame 等待), staging
    // 游标复位后覆写安全。全部 GPU 对象创建/销毁与上传录制收敛到渲染线程,
    // 主线程不再直调 vkCreate*(P1-6)。
    // Batch 为 Impl 成员(渲染线程独占; 评审修复: 不再每帧新建), 消费进度
    // 异常路径回插未消费命令。
    size_t BatchCursor = 0;
    try {
        Staging[ActiveSlot].Cursor = 0;
        CreatedThisFrame.clear();   // 上一帧录制成功提交; 本帧重新记账
        UpdatedThisFrame.clear();   // 同上(评审修复: 区域更新回滚记账)
        WhiteUploadedThisFrame = false;

        // 1) 布局懒建(渲染线程唯一写点; registerTexture 不再触碰 —— P0-2)。
        ensureBindLayouts();

        // 2) 白图: 创建 + 经本帧命令列表上传(取代独立提交 + fence 等待)。
        ensureWhiteTexture(CommandList);

        // 3) 白图就绪后补建 Set1(首次 ensureBindLayouts 时视图可能尚未就绪)。
        ensureBindLayouts();

        // 4) 消费主线程纹理命令队列。
        Batch.clear();
        {
            std::lock_guard Lock(QueueMutex);
            Batch.swap(PendingCommands);
        }
        // 评审修复: 下标遍历 —— 中途异常时未消费的命令插回队列头部, 不再
        // 随 Batch 析构静默丢弃(此前异常即整批丢失)。
        BatchCursor = 0;
        for (; BatchCursor < Batch.size(); ++BatchCursor) {
            TextureCommand& Cmd = Batch[BatchCursor];
            switch (Cmd.Kind) {
                case TextureCommand::Kind::Create: {
                    if (Cmd.Slot == 0 || Cmd.W == 0 || Cmd.H == 0 ||
                        Cmd.Pixels.size() < static_cast<size_t>(Cmd.W) * Cmd.H * 4) {
                        break;
                    }
                    if (Textures.size() < Cmd.Slot) {
                        Textures.resize(Cmd.Slot);
                    }
                    RegisteredTexture& Entry = Textures[Cmd.Slot - 1];
                    // 槽位复用前必有 Destroy 已在本批/前帧消费; 防御性清空。
                    Entry = RegisteredTexture{};
                    Entry.Width  = Cmd.W;
                    Entry.Height = Cmd.H;
                    Entry.Pixels = std::move(Cmd.Pixels);
                    if (!createTexture(Entry)) {
                        // 创建失败: 保留槽位不回收(回收会使旧句柄误指新纹理),
                        // 该槽位绘制永久回落白图。
                        Entry.Pixels.clear();
                        Entry.Width = Entry.Height = 0;
                        std::fprintf(stderr, "UIRenderer: 纹理槽位 %u 创建失败\n", Cmd.Slot);
                        break;
                    }
                    CreatedThisFrame.push_back(Cmd.Slot);   // 录制异常回滚记账
                    buildSet1(Entry);
                    recordImageUpload(CommandList, Entry, 0, 0, Entry.Width, Entry.Height,
                                      Entry.Pixels);
                    break;
                }
                case TextureCommand::Kind::Update: {
                    if (Cmd.Slot == 0 || Cmd.Slot > Textures.size()) {
                        break;
                    }
                    // 评审修复: 载荷完整性校验(尺寸不符时拷贝会越界读)。
                    if (Cmd.W == 0 || Cmd.H == 0
                        || Cmd.Pixels.size() < static_cast<size_t>(Cmd.W) * Cmd.H * 4) {
                        break;
                    }
                    RegisteredTexture& Entry = Textures[Cmd.Slot - 1];
                    if (!Entry.Texture || !Entry.Uploaded) {
                        // 设备失效重建 / 上帧录制异常回滚: 像素副本仍在 →
                        // 重建(如缺失)并整张上传(Undefined→…), 再叠加本区域。
                        if (Entry.Pixels.empty() || Entry.Width == 0 || Entry.Height == 0
                            || Entry.Pixels.size() < static_cast<size_t>(Entry.Width) * Entry.Height * 4) {
                            break;
                        }
                        if (!Entry.Texture) {
                            if (!createTexture(Entry)) {
                                break;
                            }
                            CreatedThisFrame.push_back(Cmd.Slot);
                            buildSet1(Entry);
                        }
                        recordImageUpload(CommandList, Entry, 0, 0, Entry.Width, Entry.Height,
                                          Entry.Pixels);
                    }
                    if (Cmd.X >= Entry.Width || Cmd.Y >= Entry.Height) {
                        break;
                    }
                    uint32_t const W = std::min(Cmd.W, Entry.Width - Cmd.X);
                    uint32_t const H = std::min(Cmd.H, Entry.Height - Cmd.Y);
                    if (W == 0 || H == 0) {
                        break;
                    }
                    // 同步像素副本(供未来重建上传), 再录制子矩形上传。
                    // 评审修复: 载荷行宽是 Cmd.W(钳制后 W 可能更小), 源行步进
                    // 必须按 Cmd.W 计算 —— 此前按 W 步进, 越界钳制时错行。
                    for (uint32_t Row = 0; Row < H; ++Row) {
                        std::memcpy(Entry.Pixels.data() + (static_cast<size_t>(Cmd.Y + Row) * Entry.Width + Cmd.X) * 4,
                                    Cmd.Pixels.data() + static_cast<size_t>(Row) * Cmd.W * 4,
                                    static_cast<size_t>(W) * 4);
                    }
                    recordImageUpload(CommandList, Entry, Cmd.X, Cmd.Y, W, H, Cmd.Pixels, Cmd.W);
                    UpdatedThisFrame.push_back(Cmd.Slot);   // 录制异常回滚: 本帧更新作废
                    break;
                }
                case TextureCommand::Kind::Destroy: {
                    if (Cmd.Slot > 0 && Cmd.Slot <= Textures.size()) {
                        // 释放 GPU 对象: 在途帧经命令列表保留引用(bind 组/视图),
                        // 槽位 fence 退休后自然销毁, 无在途释放问题。
                        Textures[Cmd.Slot - 1] = RegisteredTexture{};
                    }
                    {
                        std::lock_guard Lock(QueueMutex);
                        FreeSlots.push_back(Cmd.Slot);
                    }
                    break;
                }
            }
        }

        // 5) 设备失效后残留的"有像素无纹理"槽位, 或上帧录制异常回滚后
        //    "有纹理未上传"槽位(无新命令也会走到): 重建并整张上传。
        for (size_t SlotIndex = 0; SlotIndex < Textures.size(); ++SlotIndex) {
            RegisteredTexture& Entry = Textures[SlotIndex];
            bool const HasPixels = !Entry.Pixels.empty() && Entry.Width > 0 && Entry.Height > 0
                && Entry.Pixels.size() >= static_cast<size_t>(Entry.Width) * Entry.Height * 4;
            if (!HasPixels) {
                continue;
            }
            if (!Entry.Texture) {
                if (!createTexture(Entry)) {
                    continue;
                }
                CreatedThisFrame.push_back(static_cast<uint32_t>(SlotIndex + 1));
                buildSet1(Entry);
            }
            if (!Entry.Uploaded) {
                recordImageUpload(CommandList, Entry, 0, 0, Entry.Width, Entry.Height, Entry.Pixels);
            }
        }
    } catch (std::exception const& Error) {
        std::fprintf(stderr, "UIRenderer: 纹理命令消费失败: %s\n", Error.what());
        // 评审修复: 未消费的命令插回队列头部, 下帧重试(异常即整批丢弃会
        // 静默丢失纹理创建/更新)。
        if (BatchCursor < Batch.size()) {
            std::lock_guard Lock(QueueMutex);
            PendingCommands.insert(PendingCommands.begin(),
                                   std::make_move_iterator(Batch.begin() + static_cast<ptrdiff_t>(BatchCursor)),
                                   std::make_move_iterator(Batch.end()));
        }
        // 已录制的部分上传命令保持在命令列表中; 若设备失联, recordFrame 的
        // 外层异常路径会 reset 整帧, 无需在此回滚。
    }
}

rhi::TextureDescriptor UIRenderer::Impl::makeUiTextureDescriptor(uint32_t Width, uint32_t Height,
                                                                 std::string_view DebugName) const
{
    // 评审修复: createTexture/白图两处重复的描述符收敛为单点(保证行为一致)。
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
    Desc.DebugName          = DebugName;
    return Desc;
}

bool UIRenderer::Impl::createTexture(RegisteredTexture& Reg)
{
    rhi::TextureDescriptor const Desc = makeUiTextureDescriptor(Reg.Width, Reg.Height, "UI_RegisteredTexture");
    Reg.Texture = Device->createTexture(Desc);
    if (!Reg.Texture) {
        return false;
    }
    Reg.View    = Reg.Texture->getImageView();
    Reg.Sampler = Reg.Texture->getSampler();
    return Reg.View != nullptr && Reg.Sampler != nullptr;
}

void UIRenderer::Impl::buildSet1(RegisteredTexture& Reg)
{
    // 需要布局已就绪(drain 内 ensureBindLayouts 先行)。
    if (!TexLayout || !Reg.View || !Reg.Sampler) {
        Reg.Set1.reset();
        return;
    }
    rhi::BindGroupDescriptor Set1Desc;
    Set1Desc.Layout = TexLayout;
    Set1Desc.Entries.push_back(rhi::BindGroupEntry{
        0, 0, rhi::CombinedImageSamplerBinding{Reg.View, Reg.Sampler}});
    Set1Desc.DebugName = "UI_Set1_Tex";
    Reg.Set1 = Device->createBindGroup(Set1Desc);
}

uint64_t UIRenderer::Impl::stagePixels(std::span<uint8_t const> Pixels)
{
    StagingSlot& S = Staging[ActiveSlot];
    uint64_t const Aligned = (Pixels.size() + 15) / 16 * 16;
    // 容量判定必须基于"对齐游标起点 + 本次尺寸"的累计需求(仅比较单次尺寸
    // 会在游标逼近容量尾端时越界写入)。
    uint64_t const Need = S.Cursor + Aligned;
    if (!S.Buffer || S.Capacity < Need) {
        // 扩容: 旧缓冲由在途帧命令列表保留引用, 槽位 fence 退休后销毁。
        uint64_t const NewCap = std::max<uint64_t>(S.Capacity * 2, std::max<uint64_t>(Need, 1ull << 20));
        rhi::BufferDescriptor Desc;
        Desc.Size               = NewCap;
        Desc.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferSrc);
        Desc.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
        Desc.PersistentlyMapped = true;
        Desc.DebugName          = "UI_TexStaging";
        std::shared_ptr<rhi::RBuffer> Buffer = Device->createBuffer(Desc);
        if (!Buffer) {
            return InvalidStagingOffset;
        }
        void* Mapped = Buffer->map();
        if (!Mapped) {
            return InvalidStagingOffset;
        }
        S.Buffer   = std::move(Buffer);
        S.Mapped   = static_cast<uint8_t*>(Mapped);
        S.Capacity = NewCap;
    }
    S.Cursor = (S.Cursor + 15) / 16 * 16;
    if (!Pixels.empty() && S.Mapped != nullptr) {
        std::memcpy(S.Mapped + S.Cursor, Pixels.data(), Pixels.size());
    }
    uint64_t const Offset = S.Cursor;
    S.Cursor += Aligned;
    return Offset;
}

void UIRenderer::Impl::recordImageUpload(rhi::RCommandList& CommandList, RegisteredTexture& Reg,
                                         uint32_t X, uint32_t Y, uint32_t W, uint32_t H,
                                         std::span<uint8_t const> Pixels, uint32_t RowLength)
{
    if (!Reg.Texture || !Device || W == 0 || H == 0) {
        return;
    }
    uint64_t const Offset = stagePixels(Pixels);
    if (Offset == InvalidStagingOffset) {
        return;
    }
    rhi::ImageBarrier ToCopyDst{
        Reg.Texture->getImage(),
        Reg.Uploaded ? rhi::EResourceState::ShaderReadOnly : rhi::EResourceState::Undefined,
        rhi::EResourceState::CopyDst,
        {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
    CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopyDst, 1));
    rhi::BufferImageCopyRegion Region;
    Region.BufferOffset      = Offset;
    // 评审修复: 子矩形更新被钳制(W < 载荷行宽)时必须以载荷行宽为
    // BufferRowLength —— 0(紧密排列)会按钳后 W 逐行读取, 每行起点错位,
    // 脏区内容错乱。
    Region.BufferRowLength   = RowLength;
    Region.BufferImageHeight = 0;
    Region.Image             = {rhi::EImageAspect::Color, 0, 1, 0, 1};
    Region.ImageOffset       = {static_cast<int32_t>(X), static_cast<int32_t>(Y), 0};
    Region.ImageExtent       = {W, H, 1};
    CommandList.copyBufferToImage(Staging[ActiveSlot].Buffer, Reg.Texture->getImage(),
                           std::span<rhi::BufferImageCopyRegion const>(&Region, 1));
    rhi::ImageBarrier ToRead{
        Reg.Texture->getImage(), rhi::EResourceState::CopyDst, rhi::EResourceState::ShaderReadOnly,
        {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
    CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
    Reg.Uploaded = true;
}

void UIRenderer::Impl::ensureWhiteTexture(rhi::RCommandList& CommandList)
{
    if (WhiteReady) {
        return;
    }
    if (!WhiteTexture) {
        rhi::TextureDescriptor const Desc = makeUiTextureDescriptor(1, 1, "UI_WhiteTexture");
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
    if (!WhiteView || !WhiteSampler) {
        return;
    }

    // 一次性上传: 录制进本帧命令列表(渲染通道外, drain 调用点保证), 不再
    // 独立提交 + fence 等待(P1-5 同类问题一并消除)。同帧后续 UI Pass 经
    // 屏障自然读白图。
    rhi::ImageBarrier ToCopyDst{
        WhiteTexture->getImage(),
        rhi::EResourceState::Undefined,
        rhi::EResourceState::CopyDst,
        {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
    CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopyDst, 1));
    rhi::BufferImageCopyRegion Region;
    Region.BufferOffset      = 0;
    Region.BufferRowLength   = 0;
    Region.BufferImageHeight = 0;
    Region.Image             = {rhi::EImageAspect::Color, 0, 1, 0, 1};
    Region.ImageOffset       = {0, 0, 0};
    Region.ImageExtent       = {1, 1, 1};
    CommandList.copyBufferToImage(WhiteStaging, WhiteTexture->getImage(),
                           std::span<rhi::BufferImageCopyRegion const>(&Region, 1));
    rhi::ImageBarrier ToRead{
        WhiteTexture->getImage(), rhi::EResourceState::CopyDst, rhi::EResourceState::ShaderReadOnly,
        {rhi::EImageAspect::Color, 0, 1, 0, 1}, std::nullopt, std::nullopt};
    CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
    WhiteReady = true;
    WhiteUploadedThisFrame = true;
}

void UIRenderer::Impl::ensureSet0()
{
    GeometrySlot& G = Geometry[ActiveSlot];
    if (G.Ubo && G.Set0) {
        return;
    }
    if (!Layout || !UboLayout) {
        return;   // 布局未就绪(record 早退, 下帧重试)
    }
    if (!G.Ubo) {
        rhi::BufferDescriptor UboBuffer;
        UboBuffer.Size               = sizeof(UIViewportUniforms);
        UboBuffer.Usage              = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
        UboBuffer.MemoryUsage        = rhi::EMemoryUsage::CPUToGPU;
        UboBuffer.PersistentlyMapped = true;
        UboBuffer.DebugName          = "UI_ViewportUBO";
        G.Ubo = Device->createBuffer(UboBuffer);
        if (!G.Ubo) {
            return;
        }
    }
    rhi::BindGroupDescriptor Set0Desc;
    Set0Desc.Layout  = UboLayout;
    Set0Desc.Entries.push_back(rhi::BindGroupEntry{
        0, 0, rhi::BufferBinding{G.Ubo, 0, sizeof(UIViewportUniforms)}});
    Set0Desc.DebugName = "UI_Set0";
    G.Set0 = Device->createBindGroup(Set0Desc);
}

void UIRenderer::Impl::ensureBindLayouts()
{
    if (Layout) {
        // 布局已就绪: 仅补建可能缺失的白图 Set1 —— 白图上传(drain)可能晚于
        // 首次 ensureBindLayouts, WhiteView 为空时 Set1 跳过创建, 后续调用
        // 必须能补上(否则 record 早退, 界面空白)。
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
        0, sizeof(UIPushConstants)});
    PipeDesc.DebugName = "UI_PipelineLayout";
    Layout = Device->createPipelineLayout(PipeDesc);
    if (!Layout) {
        return;
    }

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
