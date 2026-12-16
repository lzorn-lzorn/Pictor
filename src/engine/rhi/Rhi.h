// Rhi.h — Render Hardware Interface.
//
// Owns the complete Vulkan 1.0 backend (instance, surface, device, swapchain,
// graphics pipeline and per-frame sync) and draws a single colored triangle.
// Vulkan is consumed through the vulkan-hpp headers (vulkan.hpp /
// vulkan_raii.hpp); all objects are managed by the vk::raii RAII wrappers.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <infra/functions/Flag.hpp>

namespace pictor::rhi{
using DeviceSizeType                          = uint64_t;
inline constexpr uint32_t QueueFamilyIgnored  = ~0u;
inline constexpr uint32_t MaxColorAttachments = 8; // @notice: 便携下限是 4, 以 limits 查询为准
inline constexpr uint32_t MaxVertexBindings   = 16;
inline constexpr uint64_t InfiniteTimeout     = std::numeric_limits<uint64_t>::max();

enum class ESupportedBackendAPI : uint8_t { Vulkan, D3D12, D3D11, OpenGL, Metal };

enum class EDeviceStatus : uint8_t { Ready, Lost, Removed, Reset, UnknownFailure };

enum class EAdapterType : uint8_t {
    Other,
    Integrated, // 集成显卡类型
    Discrete,   // 独立显卡
    Virtual,    // 虚拟显卡, 例如显卡设备在云端
    CPU         // CPU 软渲染
};

// @brief 描述的是一台物理 GPU
struct AdapterInfo {
    std::string  Name; // 现实具体显卡的名字, 例如: "NVIDIA GeForce RTX 4080"
    EAdapterType Type{EAdapterType::Other};

    // 厂商专属 workaround(驱动 bug 绕过)
    uint32_t VendorId{0}; // 具体的设备 ID: 0x10DE=NVIDIA; 0x8086=Intel; 0x1002=AMD
    uint32_t DeviceId{0};

    // 显存大小(单位字节)
    uint64_t DedicatedVideoMemoryBytes{0};

    // QueueFamily 是只有 Vulkan 才有的; 其他后端填 0,
    uint32_t GraphicsQueueFamily{0};
    uint32_t ComputeQueueFamily{0};
    uint32_t CopyQueueFamily{0};
    uint32_t PresentQueueFamily{0};
};

// ---- 资源状态: 布局/访问/阶段映射表 ----
//   Undefined         | UNDEFINED | 0 | TOP_OF_PIPE
//   PreInitialized    | PREINITIALIZED | HOST_WRITE | HOST
//   CopySrc           | TRANSFER_SRC_OPTIMAL | TRANSFER_READ | TRANSFER
//   CopyDst           | TRANSFER_DST_OPTIMAL | TRANSFER_WRITE | TRANSFER
//   VertexBuffer      | (仅 buffer) GENERAL | VERTEX_ATTRIBUTE_READ | VERTEX_INPUT
//   IndexBuffer       | (仅 buffer) GENERAL | INDEX_READ | VERTEX_INPUT
//   UniformBuffer     | (仅 buffer) GENERAL | UNIFORM_READ | 全部着色阶段|COMPUTE
//   StorageBuffer     | (仅 buffer) GENERAL | SHADER_READ|WRITE | 全部着色阶段|COMPUTE
//   IndirectArgument  | (仅 buffer) GENERAL | INDIRECT_COMMAND_READ | DRAW_INDIRECT
//   ColorAttachment   | COLOR_ATTACHMENT_OPTIMAL | COLOR_ATTACHMENT_WRITE | COLOR_ATTACHMENT_OUTPUT
//   DepthStencilWrite | DEPTH_STENCIL_ATTACHMENT_OPTIMAL | DS_ATTACHMENT_WRITE | EARLY|LATE_FRAGMENT_TESTS
//   DepthStencilRead  | DEPTH_STENCIL_READ_ONLY_OPTIMAL* | SHADER_READ | FRAGMENT
//                     | * 需 maintenance2, 否则退化为 SHADER_READ_ONLY_OPTIMAL
//   ShaderReadOnly    | SHADER_READ_ONLY_OPTIMAL | SHADER_READ | 全部着色阶段|COMPUTE
//   ShaderStorage     | GENERAL | SHADER_READ|WRITE | 全部着色阶段|COMPUTE
//   Present           | PRESENT_SRC_KHR | 0 | BOTTOM_OF_PIPE
//   General           | GENERAL | MEMORY_READ|WRITE | ALL_COMMANDS
//   DX11/GL 后端: 此表不执行 (barrier 为 no-op), 仅保留语义含义。
enum class EResourceState : uint8_t {
    Undefined,
    PreInitialized,
    CopySrc,
    CopyDst,
    VertexBuffer,
    IndexBuffer,
    UniformBuffer,
    StorageBuffer,
    IndirectArgument,
    ColorAttachment,
    DepthStencilWrite,
    DepthStencilRead,
    ShaderReadOnly,
    ShaderStorage,
    Present,
    General
};

enum class EFormat : uint32_t {
    Undefined,
    R8_UNorm, RG8_UNorm, RGBA8_UNorm, BGRA8_UNorm,
    RGBA8_sRGB, BGRA8_sRGB,
    R16_UNorm, R16_SNorm, R16_UInt, R16_SInt, R16_Float,
    RG16_Float, RGBA16_Float, RGBA16_UNorm,
    R32_UInt, R32_SInt, R32_Float, RG32_Float, RGBA32_Float,
    RGB10A2_UNorm, R11G11B10_Float,
    D16_UNorm, D32_Float, D24_UNorm_S8_UInt, D32_Float_S8_UInt, S8_UInt,
    BC1_RGBA_UNorm, BC1_RGBA_sRGB,
    BC2_UNorm, BC2_sRGB, BC3_UNorm, BC3_sRGB,
    BC4_UNorm, BC5_UNorm, BC6H_UFloat, BC7_UNorm, BC7_sRGB,
};

[[nodiscard]] inline bool isDepthFormat(EFormat Format) noexcept {
    switch (Format) {
        case EFormat::D16_UNorm:
        case EFormat::D32_Float:
        case EFormat::D24_UNorm_S8_UInt:
        case EFormat::D32_Float_S8_UInt:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] inline bool isStencilFormat(EFormat Format) noexcept {
    return Format == EFormat::D24_UNorm_S8_UInt || Format == EFormat::D32_Float_S8_UInt || Format == EFormat::S8_UInt;
}

[[nodiscard]] inline bool isCompressedFormat(EFormat Format) noexcept {
    return Format >= EFormat::BC1_RGBA_UNorm;
}

[[nodiscard]] inline uint32_t getFormatBlockSize(EFormat Format) noexcept {
    switch (Format) {
        case EFormat::R8_UNorm:
            return 1;
        case EFormat::RG8_UNorm:
        case EFormat::R16_UNorm:
        case EFormat::R16_SNorm:
        case EFormat::R16_UInt:
        case EFormat::R16_SInt:
        case EFormat::R16_Float:
        case EFormat::D16_UNorm:
            return 2;
        case EFormat::RGBA8_UNorm:
        case EFormat::BGRA8_UNorm:
        case EFormat::RGBA8_sRGB:
        case EFormat::BGRA8_sRGB:
        case EFormat::RG16_Float:
        case EFormat::R32_UInt:
        case EFormat::R32_SInt:
        case EFormat::R32_Float:
        case EFormat::RGB10A2_UNorm:
        case EFormat::R11G11B10_Float:
        case EFormat::D32_Float:
        case EFormat::D24_UNorm_S8_UInt:
        case EFormat::D32_Float_S8_UInt:
        case EFormat::S8_UInt:
            return 4;
        case EFormat::RGBA16_Float:
        case EFormat::RGBA16_UNorm:
        case EFormat::RG32_Float:
            return 8;
        case EFormat::RGBA32_Float:
            return 16;
        case EFormat::BC1_RGBA_UNorm:
        case EFormat::BC1_RGBA_sRGB:
        case EFormat::BC4_UNorm:
            return 8;
        case EFormat::BC2_UNorm:
        case EFormat::BC2_sRGB:
        case EFormat::BC3_UNorm:
        case EFormat::BC3_sRGB:
        case EFormat::BC5_UNorm:
        case EFormat::BC6H_UFloat:
        case EFormat::BC7_UNorm:
        case EFormat::BC7_sRGB:
            return 16;
        default:
            return 0;
    }
}

enum class EMemoryProperty_t : uint8_t {
    None         = 0,
    DeviceLocal  = 1 << 0,
    HostVisible  = 1 << 1,
    HostCoherent = 1 << 2,
    HostCached   = 1 << 3
};

using EMemoryProperty = infra::Flags<EMemoryProperty_t>;

enum class EMemoryUsage : uint8_t {
    Auto,
    GPUOnly,
    CPUToGPU,
    GPUToCPU,
    CPUOnly
};

enum class EBufferUsage_t : uint32_t {
    None         = 0,
    Vertex       = 1 << 0,
    Index        = 1 << 1,
    Uniform      = 1 << 2,
    Storage      = 1 << 3,
    Indirect     = 1 << 4,
    TransferSrc  = 1 << 5,
    TransferDst  = 1 << 6,
    UniformTexel = 1 << 7,
    StorageTexel = 1 << 8
};

using EBufferUsage = infra::Flags<EBufferUsage_t>;

enum class EImageUsage_t : uint32_t {
    None            = 0,
    Sampled         = 1 << 0,
    Storage         = 1 << 1,
    Target          = 1 << 2,
    DepthStencil    = 1 << 3,
    TransferSrc     = 1 << 4,
    TransferDst     = 1 << 5,
    InputAttachment = 1 << 6
};

using EImageUsage = infra::Flags<EImageUsage_t>;

enum class EImageDimension : uint8_t {
    Texture1D,
    Texture1DArray,
    Texture2D,
    Texture2DArray,
    Texture3D,
    Cube,
    CubeArray
};

enum class EImageTiling : uint8_t {
    Optimal,
    Linear
};

enum class ESharingMode : uint8_t {
    Exclusive,
    Concurrent
};

// 着色器阶段
enum class EShaderStage_t : uint32_t {
    Vertex         = 1 << 0,
    Pixel          = 1 << 1,
    Geometry       = 1 << 2,
    TessControl    = 1 << 3,
    TessEvaluation = 1 << 4,
    Compute        = 1 << 5
};

using EShaderStage = infra::Flags<EShaderStage_t>;

enum class ECommandQueueType : uint8_t {
    Graphics,
    Compute,
    Copy
};

// 硬件查询: 用来向 GPU 查询:
// - 某段命令花了多长时间, Timestamp
// - 某个管线阶段实际处理了多少数据, Occlusion / PipelineStatistics
enum class EQueryType : uint8_t {
    Timestamp, // 查询 GPU 执行到某个点时的时间戳
    Occlusion, // 查询这次绘制有多少片元/采样通过了深度测试
    PipelineStatistics // 查询图形管线各阶段被调用了多少次
};

enum class EPipelineStatistic_t : uint32_t {
    None                      = 0,      //
    InputAssemblyVertices     = 1 << 0, // 输入装配阶段读取的顶点数, 用于顶点吞吐;与 VS 调用数对比可看出后变换顶点缓存效率
    InputAssemblyPrimitives   = 1 << 1, // 装配出的图元数(三角形等), 几何总量基线
    VertexShaderInvocations   = 1 << 2, // 顶点着色器执行次数, 顶点侧负载;配合实例化检查"每顶点是否只跑一次"
    GeometryShaderInvocations = 1 << 3, // 几何着色器执行次数, 几何着色器开销比较大
    GeometryShaderPrimitives  = 1 << 4, // GS 输出的图元数, GS 是否在做几何放大(放大几倍就多几倍光栅化压力)
    ClippingInvocations       = 1 << 5, // 进入裁剪阶段的图元数, 与 IA 图元数对比 = 视锥外/背面剔除了多少
    ClippingPrimitives        = 1 << 6, // 裁剪后存活的图元数, 裁剪有效率;存活/进入 过低说明很多三角形在视锥外
    PixelShaderInvocations    = 1 << 7, // 像素(片元)着色器执行次数, PSInvocations / 屏幕分辨率 = overdraw 系数
    TessControlShaderPatches  = 1 << 8, // 曲面细分控制(hull)处理的 patch 数
    TessEvalShaderInvocations = 1 << 9, // 曲面细分求值(domain)调用次数; 细分产出的顶点量,很容易爆炸(细分因子过高)
    ComputeShaderInvocations  = 1 << 10 // compute 着色器执行次数; compute pass 负载
};

using EPipelineStatistics = infra::Flags<EPipelineStatistic_t>;

// ---- 渲染状态 ----
enum class ELoadOp : uint8_t {
    Load,     // 保留旧内容:从显存读入,在此基础上接着画(如多 pass 累积、深度预通道后复用)
    Clear,    // 用 clear value 覆盖,不读旧内容(第一帧、后处理链最常见的默认)
    DontCare
};

enum class EStoreOp : uint8_t {
    Store,    // pass 结束写回显存(后续还要采样它)
    DontCare
};

// @brief MSAA 的解析方式
enum class EResolveMode : uint8_t {
    None,     // 不解析
    Average,  // 对被像素覆盖的所有采样点取平均
    // Vk1.2 追加
    Min,
    Max,
    SampleZero
};

// @brief MSAA 的采样数, 倍数
// @notice:
// 1. 某些格式 * 采样数组合硬件不支持
// 2. 有的 API 不支持所有倍数: DX11 上限是 8(DX11 后续版本才能到 32)
enum class ESampleCount : uint32_t {
    Count1 = 1,
    Count2 = 2,
    Count4 = 4,
    Count8 = 8,
    Count16 = 16,
    Count32 = 32,
    Count64 = 64
};

// @brief 定点属性的存储格式:
enum class EVertexFormat : uint8_t {
    Float1, Float2, Float3, Float4, // 32位浮点数, 位置, UV
    Half2, Half4,                   // 16位浮点数, 法线, 切线
    UInt1, UInt2, UInt3, UInt4,     // 整数, 材质索引, 骨骼索引
    SInt1, SInt2, SInt3, SInt4,
    UNorm8x4,                       // 4 * 8, 位无符号归一化, 顶点色 RGBA8
    UNorm10_10_10_2,                // 3 * 10 位 + 2位打包, 压缩法线的标准格式
    UShort2Norm, UShort4Norm        // 16 位归一化, 纹理坐标, 压缩法线
};

// @brief 索引缓冲元素位宽
enum class EIndexFormat : uint8_t {
    None,   // 非索引绘制(draw 而非 drawIndexed)
    UInt16, // 2 字节,单网格最多 65535 个顶点,省一半带宽
    UInt32  //  字节,大网格
};

// @brief 图元装配的方式: 顶点如何组成图元
enum class EPrimitiveTopology : uint8_t {
    PointList,       // 每 1 顶点 = 1 点
    LineList,        // 每 2 顶点一条线
    LineStrip,       // 首尾相连的折线
    TriangleList,    // 每 3 顶点一个三角形(默认)
    TriangleStrip,   // 每新增 1 顶点 + 前 2 个 = 新三角形(索引省 2/3)
    TriangleFan,     // 中心点 + 一圈顶点, Vulkan 不支持, 默认转为 TriangleStrip
    PatchList        // 曲面细分的输入 patch,配合 PatchControlPoints
};

// @notice: TriangleFan Vulkan 不支持 (管线创建失败), 引擎应转 TriangleStrip
enum class EVertexInputRate : uint8_t { PerVertex, PerInstance };

// @brief 绑定到 Shader 的资源类型
enum class EDescriptorType : uint8_t {
    Sampler,                                        // 独立采样器(与图像分开绑定)
    CombinedImageSampler,                           // 图像 + 采样器合并绑定(GL 传统风格)
    SampledImage,                                   // 只读采样图像(texture())
    StorageImage,                                   // 可读写图像(imageLoad/imageStore,compute 常用)
    UniformTexelBuffer, StorageTexelBuffer,         // texel buffer(只读/读写)
    UniformBuffer,                                  // 只读常量缓冲(camera、per-frame 数据)
    StorageBuffer,                                  // 读写结构化缓冲(粒子、光列表)
    DynamicUniformBuffer, DynamicStorageBuffer,     // 带动态偏移:一个 bind group 服务多个对象,绑定时给 offset
    InputAttachment                                 // subpass 输入附件(TBDR 移动端优化,对应 Capabilities.Subpasses)
};

// @brief 纹理采样过滤
enum class EFilterMode : uint8_t {
    Nearest,    // 最近邻(像素风、ID/数据纹理——非颜色数据必须用它);
    Linear      // 双线性插值(普通纹理), mip 层级之间的过滤由 SamplerDescriptor::MipFilter 单独控制
};

// 纹理坐标超出 [0,1] 时 GPU 的行为
enum class ESamplerAddressMode : uint8_t {
    Repeat,             // 平铺重复(地砖)
    MirroredRepeat,     // 镜像平铺(无缝重复)
    ClampToEdge,        // 夹到边缘颜色
    ClampToBorder,      // 越界返回边界色(配合 EBorderColor,阴影贴图常用)
    MirrorClampToEdge   // 镜像一次后夹紧(Vulkan/GL 有,DX11 无)
};

// @brief 边界色取值, 配合 ClampToBorder
// @notice DX11 border color 固定为透明黑; 其余后端按枚举映射
enum class EBorderColor : uint8_t {
    FloatTransparentBlack,
    FloatOpaqueBlack,
    FloatOpaqueWhite,
    IntTransparentBlack,
    IntOpaqueBlack,
    IntOpaqueWhite
};

enum class ECompareOp : uint8_t {
    Never,
    Less,
    Equal,
    LessEqual,
    Greater,
    NotEqual,
    GreaterEqual,
    Always
};

// 混合方程 ====================================================================================
// @brief 输出 = SrcColor * SrcFactor {EBlendOp} DstColor * DstFactor
//  - One + Zero(不透明)
//  - SrcAlpha + OneMinusSrcAlpha(标准 alpha 混合)
//  - One + One(加法发光粒子)
//  - ConstantColor + OneMinusConstantColor(常量混合)
enum class EBlendFactor : uint8_t {
    Zero, One,
    SrcColor, OneMinusSrcColor,
    SrcAlpha, OneMinusSrcAlpha,
    DstColor, OneMinusDstColor, DstAlpha, OneMinusDstAlpha,
    SrcAlphaSaturate, ConstantColor, OneMinusConstantColor, ConstantAlpha, OneMinusConstantAlpha
};

// @brief 操作:
//  - Add 默认
//  - Subtract/ReverseSubtract(相减)
//  - Min/Max(最大/最小混合,地形、粒子合并用)
// @notice DX11 不支持 per-RT 独立混合(Capabilities.IndependentBlend),附件混合不一致时管线创建失败
enum class EBlendOp : uint8_t {
    Add,
    Subtract,
    ReverseSubtract,
    Min,
    Max
};

// 不走混合方程, 直接把 src 与 dst 像素按位运算(AND/OR/XOR/COPY/INVERT 等 16 种),用于调色板动画, XOR 高亮等特效.与混合互斥(只能二选一)
// LogicOp: Vulkan/GL 有; D3D 系无 -> Capabilities.LogicOp
enum class ELogicOp : uint8_t {
    Clear,
    And,
    AndReverse,
    Copy,
    AndInverted,
    NoOp,
    Xor,
    Or,
    Nor,
    Equivalent,
    Invert,
    OrReverse,
    CopyInverted,
    OrInverted,
    Nand,
    Set
};

// 模板测试通过/失败后的操作
enum class EStencilOp : uint8_t {
    Keep,               // 保持
    Zero,               // 清零
    Replace,            // 写入 reference 的值
    IncrementAndClamp,
    DecrementAndClamp,
    Invert,             // Invert(取反)
    IncrementAndWrap,
    DecrementAndWrap
};

// @brief 面剔除
enum class ECullMode : uint8_t {
    None,   // 双面渲染(树叶、布)
    Front,  // 剔除正面
    Back    // 剔除背面
};

// @brief 填充模式
enum class EFillMode : uint8_t {
    Solid,      // 实体
    Wireframe   // 线框
};

// @brief 哪一面算正面
enum class EFrontFace : uint8_t {
    CounterClockwise,   // 逆时针
    Clockwise           // 顺时针
};

// @brief 颜色通道写掩码
// R/G/B/A 组合(实际是位标志,不是 enum class 的普通值)
// 深度预通道关闭全部颜色写入;阴影贴图只写 alpha;调试时隔离某通道
enum class EColorWriteMask_t : uint8_t {
    None = 0,
    R = 1,
    G = 2,
    B = 4,
    A = 8,
    All = 0xF
};

using EColorWriteMask = infra::Flags<EColorWriteMask_t>;

// @brief 哪些状态在管线创建后仍可变
// 动态状态: 在管线创建时声明 (Vulkan 需要; DX11/GL 为自由状态机, 声明仅作提示)
enum class EDynamicState_t : uint32_t {
    None               = 0,
    Viewport           = 1 << 0,
    Scissor            = 1 << 1,
    LineWidth          = 1 << 2,
    DepthBias          = 1 << 3,
    BlendConstants     = 1 << 4,
    DepthBounds        = 1 << 5,
    StencilCompareMask = 1 << 6,
    StencilWriteMask   = 1 << 7,
    StencilReference   = 1 << 8
};

using EDynamicStates = infra::Flags<EDynamicState_t>;

// @brief 呈现策略, 垂直同步
// @notice DX11/GL 一般只有 Immediate/Fifo
enum class EPresentMode : uint8_t {
    Immediate,      // 画完立刻上屏,可能撕裂
    Fifo,           // 硬 vsync:队列满则阻塞等待(最稳,延迟最高)
    FifoRelaxed,    // vsync,但帧率掉下刷新率时不阻塞(允许撕裂一次,减少卡顿)
    Mailbox         // 后缓冲存最新帧,新帧覆盖旧帧:不撕裂 + 低延迟(推荐,Vulkan/D3D12 flip)
};

// @brief 呈现颜色空间
enum class EColorSpace : uint8_t {
    SRGB_Nonlinear,     // 标准 sRGB 输出(最常见的显示器输出)
    ExtendedSRGBLinear  // 线性扩展范围(高级 HDR/FP16 输出)
};

enum class EImageAspect : uint8_t {
    Color,
    Depth,
    Stencil,
    DepthStencil
};

enum class EShaderBinaryFormat : uint8_t {
    SPIRV,
    DXIL,
    DXBC,
    MetalLib,
    GLSL
};

// ---- 设备限制 / 特性 / 能力 ----
struct DeviceLimits {
    uint32_t MaxImageDimension2D                 = {0}; // 单张 2D 纹理一边的最大尺寸(如 16384);
    uint32_t MaxImageArrayLayers                 = {0}; // 纹理数组层数上限(如 2048).
    uint32_t MaxColorAttachments                 = {0}; // 一次 beginRendering 最多绑几个颜色附件
    uint32_t MaxFramebufferWidth                 = {0}; // 渲染目标最大宽/高
    uint32_t MaxFramebufferHeight                = {0};
    uint32_t MaxViewports                        = {1}; // 一次最多激活几个视口
    uint32_t MaxPushConstantsSize                = {0}; // push constant 最大字节数(Vulkan 规范下限 128)
    uint32_t MaxBoundDescriptorSets              = {0}; // 同时绑定的 bind group 数量
    uint32_t MaxPerStageDescriptorSamplers       = {0}; // 单个着色器阶段能用的采样器数
    uint32_t MaxPerStageDescriptorUniformBuffers = {0}; // 单阶段 UBO 数
    uint32_t MaxPerStageDescriptorStorageBuffers = {0}; // 单阶段 SSBO 数
    uint32_t MaxPerStageDescriptorSampledImages  = {0}; // 单阶段采样图像数
    uint32_t MaxPerStageDescriptorStorageImages  = {0}; // 单阶段读写图像数
    uint32_t MaxDescriptorSetUniformBuffers      = {0}; // 单个 bind group 内 UBO 总数
    uint32_t MaxDescriptorSetStorageBuffers      = {0}; // 单个 bind group 内 SSBO 总数
    float    MaxSamplerAnisotropy                = {1.0f}; // 各向异性过滤最大倍数(2/4/8/16)
    float    MaxSamplerLodBias                   = {0.0f}; // LOD 偏移最大绝对值
    uint32_t MaxComputeWorkGroupCountX           = {0}; // Compute: dispatch() 的组数上限(如 65535×65535×65535)
    uint32_t MaxComputeWorkGroupCountY           = {0};
    uint32_t MaxComputeWorkGroupCountZ           = {0};
    uint32_t MaxComputeWorkGroupSizeX            = {0}; // Compute: 单个 workgroup 每维最大线程数(如 1024/1024/64)
    uint32_t MaxComputeWorkGroupSizeY            = {0};
    uint32_t MaxComputeWorkGroupSizeZ            = {0};
    uint32_t MaxComputeWorkGroupInvocations      = {0}; // Compute: 单 workgroup 总线程数上限(如 1024)
    uint32_t MaxSampleMaskWords                  = {0}; // MSAA 采样掩码的字数(1 = 最多 32 采样点)
    uint64_t MinUniformBufferOffsetAlignment     = {256}; // 动态 UBO 偏移必须是对齐值的整数倍; DX11 cbuffer 对齐是 256 -> 便携下限
    uint64_t MinStorageBufferOffsetAlignment     = {16}; // 动态 SSBO 偏移对齐
    uint64_t MinMemoryMapAlignment               = {64}; // map() 返回地址的对齐
    uint64_t NonCoherentAtomSize                 = {1}; // 非一致内存 flush/invalidate 的地址与长度必须对齐到它. DX11/GL 无意义, 报 1
    uint64_t OptimalBufferCopyOffsetAlignment    = {1}; // 最优拷贝偏移对齐(非强制), 拷贝路径按它对齐以获得满带宽
    uint64_t OptimalBufferCopyRowPitchAlignment  = {1}; // 最优行距对齐(非强制), 纹理上传的行距按它对齐
    uint32_t TimestampValidBits                  = {0}; // 时间戳计数器的有效位数(如 64)
    double   TimestampPeriodNanoseconds          = {0.0}; // 一个 tick 对应的纳秒数
};

struct DeviceFeatures {
    bool GeometryShader          = {false}; // GeometryShader; 用几何着色器; 管线创建失败(Vulkan 不启用该特性就是非法)
    bool TessellationShader      = {false}; // TessellationShader; 用曲面细分(Hull/Domain); 同上
    bool DepthClamp              = {false}; // ComputeShader; 用 compute pipeline; 同上(现代 GPU 恒真,但 DX9 级设备无)
    bool DepthBiasClamp          = {false}; // DepthClamp; 深度测试后钳制而非裁剪超出 [0,1] 的片元(阴影贴图避免近裁面丢几何); 深度行为不符合预期
    bool FillModeNonSolid        = {false}; // DepthBiasClamp; depth bias 可设最大钳制值(阴影 acne 抑制); 钳制参数被忽略
    bool WideLines               = {false}; // FillModeNonSolid; EFillMode::Wireframe 线框; 管线创建失败
    bool SampleRateShading       = {false}; // WideLines; LineWidth > 1; 宽度被强制为 1(或失败)
    bool AlphaToOne              = {false}; // SampleRateShading; 逐采样着色(sample shading)——纹理采样发生在每个 MSAA 样本而非每像素(金属细线抗锯齿); 开启标志被忽略,还是逐像素
    bool IndependentBlend        = {false}; // AlphaToOne; 多重采样下 alpha 钳到 1(经典覆盖技术); 同上
    bool SamplerAnisotropy       = {false}; // IndependentBlend; 每个颜色附件独立混合状态; 只能全局一套混合(DX11 恒 false 的原因就在这)
    bool TextureCompressionBC    = {false}; // SamplerAnisotropy; 各向异性过滤(斜视角地面纹理清晰度关键); 采样器退化为三线性
    bool PipelineStatisticsQuery = {false}; // TextureCompressionBC; BC1–BC7 压缩纹理(桌面标准压缩格式); 纹理创建失败
    bool OcclusionQueryPrecise   = {false}; // PipelineStatisticsQuery; 上一轮讲的流水线计数器查询; 查询池创建失败
    bool ComputeShader           = {false}; // OcclusionQueryPrecise; 遮挡查询返回精确通过数(否则只能拿到"是否为 0"的提示); 精度降级
};

// API 能力: 决定引擎走哪条实现路径 (与硬件特性无关)
struct BackendCapabilities {
    bool ExplicitBarriers           = {false}; // Vulkan/D3D12/Metal true; DX11/GL false(no-op)
    bool PipelineObjects            = {false}; // 真 PSO 编译; GL 为状态机+program
    bool MultipleQueues             = {false}; // 多个执行队列
    bool AsyncCompute               = {false};
    bool TimelineSemaphores         = {false};
    bool Subpasses                  = {false}; // input attachment / TBDR 路径
    bool MemoryAliasing             = {false}; // transient heap + placed resource
    bool PushConstantsNative        = {false}; // 否则 uniform/cbuffer 模拟
    bool SecondaryCommandLists      = {false};
    bool Events                     = {false};
    bool QueryResultCopyToBuffer    = {false}; // DX11 为 false (CPU 读回)
    bool PipelineCache              = {false};
    bool SpecializationConstants    = {false};
    bool IndependentBlend           = {false}; // DX11 为 false
    bool LogicOp                    = {false}; // Vulkan/GL true; D3D 系 false
    bool DepthBounds                = {false}; // Vulkan/GL(ext) true; D3D 系 false
    bool MultiViewport              = {false};
    bool PresentMailbox             = {false};
    bool DepthStencilReadOnlyLayout = {false}; // maintenance2 等
};

// 引擎声明必备项; 不满足 则 createDevice 返回 nullptr
struct DeviceRequirements {
    DeviceFeatures      RequiredFeatures     = {};
    BackendCapabilities RequiredCapabilities = {};
};

[[nodiscard]] constexpr double timestampTicksToNanoseconds(uint64_t Ticks, double PeriodNs) noexcept {
    return PeriodNs > 0.0 ? static_cast<double>(Ticks) * PeriodNs : 0.0;
}

// ---- 前向声明 ----
class RBuffer;
class RImage;
class RImageView;
class RSampler;
class RShader;
class RBindGroupLayout;
class RBindGroup;
class RPipelineLayout;
class RPipeline;
class RPipelineCache;
class RRenderPass;
class RFramebuffer;
class RFence;
class RSemaphore;
class REvent;
class RQueryPool;
class RCommandList;
class RQueue;
class RSwapchain;
class RTransientHeap;
class RTexture;
class RDevice;
class IRHI;

// ============================ 描述结构 ============================

struct ClearColorValue {
    float R = 0, G = 0, B = 0, A = 1;
};

struct ClearDepthStencilValue {
    float    Depth   = 1.0f;
    uint32_t Stencil = 0;
};

using ClearValue = std::variant<ClearColorValue, ClearDepthStencilValue>;

struct Viewport {
    float X = 0, Y = 0, Width = 0, Height = 0, MinDepth = 0, MaxDepth = 1;
};

struct RenderArea {
    int32_t  X     = 0, Y      = 0;
    uint32_t Width = 0, Height = 0;
};

struct ImageSubresourceRange {
    EImageAspect Aspect  = EImageAspect::Color;
    uint32_t     BaseMip = 0, MipCount = 1, BaseLayer = 0, LayerCount = 1;
};

struct ImageBarrier {
    std::shared_ptr<RImage> Image;
    EResourceState          Before{EResourceState::Undefined};
    EResourceState          After{EResourceState::Undefined};
    ImageSubresourceRange   Range{};
    std::optional<uint32_t> SourceQueueFamily; // Vulkan 提示; 其余后端忽略
    std::optional<uint32_t> DestinationQueueFamily;
};

struct BufferBarrier {
    std::shared_ptr<RBuffer> Buffer;
    EResourceState           Before{EResourceState::Undefined};
    EResourceState           After{EResourceState::Undefined};
    DeviceSizeType           Offset{0}, Size{0}; // 0 = 整块
    std::optional<uint32_t>  SourceQueueFamily;
    std::optional<uint32_t>  DestinationQueueFamily;
};

struct GlobalBarrier {
    EResourceState Before{EResourceState::General}, After{EResourceState::General};
};

struct BufferCopyRegion {
    DeviceSizeType SourceOffset = 0, DestinationOffset = 0, Size = 0;
};

struct ImageOffset3D {
    int32_t X = 0, Y = 0, Z = 0;
};

struct ImageExtent3D {
    uint32_t Width = 1, Height = 1, Depth = 1;
};

struct BufferImageCopyRegion {
    DeviceSizeType        BufferOffset    = 0;
    uint32_t              BufferRowLength = 0, BufferImageHeight = 0; // 0 = 紧密排列
    ImageSubresourceRange Image{};
    ImageOffset3D         ImageOffset{};
    ImageExtent3D         ImageExtent{};
};

struct ImageCopyRegion {
    ImageSubresourceRange Source{},       Destination{};
    ImageOffset3D         SourceOffset{}, DestinationOffset{};
    ImageExtent3D         Extent{};
};

struct ImageBlitRegion {
    ImageSubresourceRange        Source{},        Destination{};
    std::array<ImageOffset3D, 2> SourceOffsets{}, DestinationOffsets{};
};

struct ImageResolveRegion {
    ImageSubresourceRange Source{},       Destination{};
    ImageOffset3D         SourceOffset{}, DestinationOffset{};
    ImageExtent3D         Extent{};
};

struct VertexBufferBinding {
    std::shared_ptr<RBuffer> Buffer;
    DeviceSizeType           Offset = 0;
};

// ---- 渲染签名与附件 (便携核心渲染模型) ----
struct RenderingSignature {
    std::array<EFormat, MaxColorAttachments> ColorFormats{}; // 未用槽 = Undefined
    uint32_t                                 ColorAttachmentCount{0};
    EFormat                                  DepthFormat{EFormat::Undefined};
    EFormat                                  StencilFormat{EFormat::Undefined};
    ESampleCount                             Samples{ESampleCount::Count1};

    bool operator==(const RenderingSignature &) const = default;
};

struct ColorAttachmentInfo {
    std::shared_ptr<RImageView> View;
    ELoadOp                     LoadOp{ELoadOp::Clear};
    EStoreOp                    StoreOp{EStoreOp::Store};
    ClearColorValue             ClearValue{};
    std::shared_ptr<RImageView> ResolveView; // MSAA 解析目标
    EResolveMode                ResolveMode{EResolveMode::None};
    EResourceState              InitialState{EResourceState::Undefined}; // LoadOp=Load 时必须给出真实进入状态
};

struct DepthStencilAspectOps {
    ELoadOp  LoadOp{ELoadOp::Clear};
    EStoreOp StoreOp{EStoreOp::Store};
};

struct DepthStencilAttachmentInfo {
    std::shared_ptr<RImageView> View;
    EResourceState              InitialState{EResourceState::Undefined};
    DepthStencilAspectOps       Depth{};
    DepthStencilAspectOps       Stencil{ELoadOp::DontCare, EStoreOp::DontCare};
    ClearDepthStencilValue      ClearValue{};
};

// beginRendering 前后状态契约:
//   进入: 附件按 InitialState (默认 Undefined); Vulkan 后端据此合成 initialLayout,
//         vkCmdBeginRenderPass 自动完成到 attachment layout 的转换; 其他后端忽略。
//   结束: 颜色附件 = ColorAttachment, 深度/模板 = DepthStencilWrite。
//         引擎后续 barrier 一律从这两个状态出发 (或 Present, 若直接呈现)。
struct RenderingInfo {
    RenderArea                           Area{};
    std::span<const ColorAttachmentInfo> Colors{}; // 调用期间有效
    const DepthStencilAttachmentInfo*    DepthStencil = nullptr;
    uint32_t                             LayerCount{1};
};

// ---- 可选 subpass 扩展 (仅 Capabilities.Subpasses) ----
struct AttachmentDescription {
    EFormat        Format{EFormat::Undefined};
    ESampleCount   Samples{ESampleCount::Count1};
    ELoadOp        LoadOp{ELoadOp::DontCare};
    EStoreOp       StoreOp{EStoreOp::DontCare};
    ELoadOp        StencilLoadOp{ELoadOp::DontCare};
    EStoreOp       StencilStoreOp{EStoreOp::DontCare};
    EResourceState InitialState{EResourceState::Undefined};
    EResourceState FinalState{EResourceState::General};
};

struct SubpassDescription {
    std::vector<uint32_t>   ColorAttachmentRefs;
    std::optional<uint32_t> DepthStencilRef;
    std::vector<uint32_t>   InputRefs; // input attachment (TBDR)
    std::vector<uint32_t>   ResolveRefs;
};

struct RenderPassDescriptor {
    std::vector<AttachmentDescription> Attachments;
    std::vector<SubpassDescription>    Subpasses;
    std::string                        DebugName;
};

struct FramebufferDescriptor {
    std::shared_ptr<RRenderPass>              RenderPass;
    std::vector<std::shared_ptr<RImageView> > Attachments;
    uint32_t                                  Width{1}, Height{1}, Layers{1};
};

// ---- 资源描述 ----
struct BufferDescriptor {
    DeviceSizeType  Size{0};
    EBufferUsage    Usage{};
    EMemoryUsage    MemoryUsage{EMemoryUsage::Auto};
    EMemoryProperty RequiredProperties{EMemoryProperty_t::DeviceLocal}; // 旧后端仅提示
    EMemoryProperty PreferredProperties{};
    bool            PersistentlyMapped{false};
    std::string     DebugName;
};

struct ImageDescriptor {
    EFormat         Format{EFormat::Undefined};
    EImageDimension Dimension{EImageDimension::Texture2D};
    uint32_t        Width{1}, Height{1}, Depth{1}, MipLevels{1}, ArrayLayers{1};
    ESampleCount    Samples{ESampleCount::Count1};
    EImageUsage     Usage{};
    ESharingMode    SharingMode{ESharingMode::Exclusive};
    EImageTiling    Tiling{EImageTiling::Optimal};
    EMemoryUsage    MemoryUsage{EMemoryUsage::Auto};
    EMemoryProperty RequiredProperties{EMemoryProperty_t::DeviceLocal};
    std::string     DebugName;
};

struct ImageViewDescriptor {
    std::shared_ptr<RImage> Image;
    EFormat                 Format{EFormat::Undefined}; // Undefined = 继承
    EImageDimension         Dimension{EImageDimension::Texture2D};
    EImageAspect            Aspect{EImageAspect::Color};
    uint32_t                BaseMip{0}, MipCount{1}, BaseLayer{0}, LayerCount{1};
};

struct SamplerDescriptor {
    EFilterMode         MinFilter{EFilterMode::Linear},        MagFilter{EFilterMode::Linear},        MipFilter{EFilterMode::Linear};
    ESamplerAddressMode AddressU{ESamplerAddressMode::Repeat}, AddressV{ESamplerAddressMode::Repeat}, AddressW{ESamplerAddressMode::Repeat};
    EBorderColor        BorderColor{EBorderColor::FloatOpaqueBlack};
    float               MipLodBias{0}, MinLod{0}, MaxLod{1000.0f}, MaxAnisotropy{1.0f};
    bool                CompareEnable{false};
    ECompareOp          CompareOp{ECompareOp::Always};
    std::string         DebugName;
};

struct TextureDescriptor {
    ImageDescriptor   Image{};
    SamplerDescriptor Sampler{};
    std::string       DebugName;
};

struct TransientHeapDescriptor {
    DeviceSizeType  Size{0};
    DeviceSizeType  Alignment{1};
    uint32_t        MemoryTypeBits{0}; // Vulkan/D3D12 语义; 旧后端无此概念
    EMemoryProperty RequiredProperties{EMemoryProperty_t::DeviceLocal};
    std::string     DebugName;
};

// ---- Shader / 绑定 ----
struct ShaderBinary {
    EShaderBinaryFormat    Format{EShaderBinaryFormat::SPIRV};
    std::vector<std::byte> Data; // 引擎构建期按目标后端产出
};

struct ShaderDescriptor {
    EShaderStage_t Stage{EShaderStage_t::Vertex};
    ShaderBinary   Binary;
    std::string    EntryPoint{"main"}; // DX 需要; GL 忽略
    uint64_t       ContentHash{0};
    std::string    DebugName;
};

// SpecializationConstant 仅 Capabilities.SpecializationConstants 后端生效;
// 旧后端 (DX11/GL) 收到非空 specialization → 管线创建失败, 引擎走变体回退。
struct SpecializationConstant {
    uint32_t               Id = 0;
    std::vector<std::byte> Data;
};

struct PipelineShaderStage {
    std::shared_ptr<RShader>            Shader;
    std::vector<SpecializationConstant> Specialization;
};

struct BindGroupLayoutEntry {
    uint32_t        Binding = 0;
    EDescriptorType Type{EDescriptorType::UniformBuffer};
    uint32_t        ArrayCount = 1;
    EShaderStage    Visibility{EShaderStage_t::Vertex};
};

struct BindGroupLayoutDescriptor {
    std::vector<BindGroupLayoutEntry> Entries;
    std::string                       DebugName;
};

struct BufferBinding {
    std::shared_ptr<RBuffer> Buffer;
    DeviceSizeType           Offset = 0, Size = 0;
};

struct TextureBinding {
    std::shared_ptr<RImageView> View;
}; // ShaderReadOnly
struct StorageTextureBinding {
    std::shared_ptr<RImageView> View;
}; // GENERAL
struct TexelBufferBinding {
    std::shared_ptr<RBuffer> Buffer;
    DeviceSizeType           Offset = 0, Size = 0;
};

struct SamplerBinding {
    std::shared_ptr<RSampler> Sampler;
};

struct CombinedImageSamplerBinding {
    std::shared_ptr<RImageView> View;
    std::shared_ptr<RSampler>   Sampler;
};

using BindGroupResource = std::variant<BufferBinding, TexelBufferBinding, TextureBinding, StorageTextureBinding, SamplerBinding, CombinedImageSamplerBinding>;

struct BindGroupEntry {
    uint32_t          Binding = 0, ArrayElement = 0;
    BindGroupResource Resource;
};

struct BindGroupDescriptor {
    std::shared_ptr<RBindGroupLayout> Layout;
    std::vector<BindGroupEntry>       Entries;
    std::string                       DebugName;
};

struct PushConstantRange {
    EShaderStage Stages{};
    uint32_t     Offset = 0, Size = 0;
};

struct PipelineLayoutDescriptor {
    std::vector<std::shared_ptr<RBindGroupLayout> > BindGroupLayouts;
    std::vector<PushConstantRange>                  PushConstantRanges;
    std::string                                     DebugName;
};

// 契约: bind group layout 必须与 shader 反射一致 (引擎构建期保证);
// GL 后端按 layout 映射 uniform location / 纹理单元, DX11 映射 slot。

// ---- 图形管线状态 ----
struct VertexBufferLayout {
    uint32_t         Binding = 0, Stride = 0;
    EVertexInputRate Rate{EVertexInputRate::PerVertex};
};

struct VertexAttribute {
    uint32_t      Location = 0, Binding = 0, Offset = 0;
    EVertexFormat Format{EVertexFormat::Float3};
};

struct VertexInputState {
    std::vector<VertexBufferLayout> Buffers;
    std::vector<VertexAttribute>    Attributes;
};

struct InputAssemblyState {
    EPrimitiveTopology Topology{EPrimitiveTopology::TriangleList};
    bool               PrimitiveRestart{false};
    uint32_t           PatchControlPoints{0};
};

struct RasterizerState {
    EFillMode  Fill{EFillMode::Solid};
    ECullMode  Cull{ECullMode::Back};
    EFrontFace FrontFace{EFrontFace::CounterClockwise};
    bool       DepthClamp{false},    Discard{false},    DepthBiasEnable{false};
    float      DepthBiasConstant{0}, DepthBiasClamp{0}, DepthBiasSlope{0};
    float      LineWidth{1.0f};
};

struct MultisampleState {
    bool     SampleShading{false};
    float    MinSampleShading{0};
    uint32_t SampleMask{~0u};
    bool     AlphaToCoverage{false}, AlphaToOne{false};
};

struct StencilFaceState {
    EStencilOp Fail{EStencilOp::Keep}, Pass{EStencilOp::Keep}, DepthFail{EStencilOp::Keep};
    ECompareOp Compare{ECompareOp::Always};
    uint32_t   CompareMask{~0u}, WriteMask{~0u}, Reference{0};
};

struct DepthStencilState {
    bool             DepthTest{false}, DepthWrite{false}, DepthBoundsTest{false};
    ECompareOp       DepthCompare{ECompareOp::Less};
    float            MinDepthBounds{0}, MaxDepthBounds{1};
    bool             StencilTest{false};
    StencilFaceState Front{}, Back{};
};

struct BlendComponent {
    EBlendFactor Src{EBlendFactor::One}, Dst{EBlendFactor::Zero};
    EBlendOp     Op{EBlendOp::Add};
};

struct ColorTargetBlendState {
    bool            Enable{false};
    BlendComponent  Color{}, Alpha{};
    EColorWriteMask WriteMask{EColorWriteMask_t::All};
};

struct BlendState {
    std::array<ColorTargetBlendState, MaxColorAttachments> Attachments{};
    bool                                                   LogicOpEnable{false}; // 需 Capabilities.LogicOp
    ELogicOp                                               LogicOp{ELogicOp::Copy};
};

// 契约: 无 IndependentBlend 的后端 (DX11), 所有附件混合必须一致, 否则创建失败
struct PipelineCacheDescriptor {
    std::vector<std::byte> InitialData;
    std::string            DebugName;
};

struct GraphicsPipelineDescriptor {
    std::shared_ptr<RPipelineLayout> Layout;
    RenderingSignature               Rendering{};       // 全后端通用兼容键
    std::shared_ptr<RRenderPass>     SubpassRenderPass; // 可选: 仅 Subpasses 后端
    uint32_t                         SubpassIndex{0};
    PipelineShaderStage              Vertex, Pixel, Geometry, TessControl, TessEvaluation;
    VertexInputState                 VertexInput{};
    InputAssemblyState               InputAssembly{};
    RasterizerState                  Rasterizer{};
    MultisampleState                 Multisample{};
    DepthStencilState                DepthStencil{};
    BlendState                       Blend{};
    EDynamicStates                   DynamicStates{EDynamicState_t::Viewport | EDynamicState_t::Scissor};
    std::shared_ptr<RPipelineCache>  Cache;
    std::string                      DebugName;
};

struct ComputePipelineDescriptor {
    std::shared_ptr<RPipelineLayout> Layout;
    PipelineShaderStage              Compute;
    std::shared_ptr<RPipelineCache>  Cache;
    std::string                      DebugName;
};

struct QueryPoolDescriptor {
    EQueryType          Type{EQueryType::Timestamp};
    uint32_t            Count{1};
    EPipelineStatistics Statistics{};
    std::string         DebugName;
};

// ---- 命令列表 / 队列 ----
enum class ECommandListState : uint8_t { Initial, Recording, Executable, Pending, Invalid };

enum class ECommandListLevel : uint8_t { Primary, Secondary };

struct SecondaryInheritance {
    RenderingSignature Signature{};
    uint32_t           SubpassIndex{0};
};

struct CommandListDescriptor {
    ECommandQueueType                   QueueType{ECommandQueueType::Graphics};
    ECommandListLevel                   Level{ECommandListLevel::Primary};
    std::optional<SecondaryInheritance> Inheritance; // 1.0 二级列表必须提供
};

struct SemaphoreWaitInfo {
    std::shared_ptr<RSemaphore> Semaphore;
    EShaderStage                WaitStage{EShaderStage_t::Pixel};
};

struct QueueSubmitDescriptor {
    std::span<const std::shared_ptr<RCommandList>> CommandLists;
    std::span<const SemaphoreWaitInfo>             Waits;
    std::span<const std::shared_ptr<RSemaphore>>   Signals;
    std::shared_ptr<RFence>                        Fence;
};

// ---- 交换链 ----
enum class EAcquireStatus : uint8_t { Success, Suboptimal, OutOfDate, SurfaceLost, DeviceLost, NotReady };

enum class EPresentStatus : uint8_t { Success, Suboptimal, OutOfDate, SurfaceLost, DeviceLost };

struct SurfaceFormat {
    EFormat     Format{EFormat::Undefined};
    EColorSpace ColorSpace{EColorSpace::SRGB_Nonlinear};
};

struct SwapchainCapabilities {
    uint32_t                   MinImageCount = 0, MaxImageCount = 0;
    uint32_t                   MinWidth      = 0, MinHeight     = 0, MaxWidth = 0, MaxHeight = 0;
    std::vector<SurfaceFormat> Formats;
    std::vector<EPresentMode>  PresentModes;
};

struct SwapchainDescriptor {
    uint32_t     Width{1}, Height{1};
    EFormat      PreferredFormat{EFormat::BGRA8_sRGB};
    EColorSpace  ColorSpace{EColorSpace::SRGB_Nonlinear};
    EPresentMode PreferredPresentMode{EPresentMode::Mailbox};
    EImageUsage  ImageUsage{EImageUsage_t::Target};
    uint32_t     MinImageCount{2};
    bool         Clipped{true};
    std::string  DebugName;
};

struct AcquireResult {
    EAcquireStatus Status{EAcquireStatus::NotReady};
    uint32_t       ImageIndex{0};
    uint64_t       Generation{0};
};

struct PresentDescriptor {
    std::shared_ptr<RSwapchain>                  Swapchain;
    uint32_t                                     ImageIndex{0};
    uint64_t                                     Generation{0};
    std::span<const std::shared_ptr<RSemaphore>> Waits;
};

// ============================ 对象接口 ============================

class RBuffer {
public:
    virtual ~RBuffer() = default;

    RBuffer(const RBuffer &) = delete;

    RBuffer &operator=(const RBuffer &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const BufferDescriptor &getDescriptor() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

    // 契约: 仅 CPU 可访问缓冲保证直接可用; GPUOnly 可拒绝 (nullptr) 或模拟 (staging 拷贝)
    [[nodiscard]] virtual void *map(DeviceSizeType Offset = 0, DeviceSizeType Size = 0) = 0;

    virtual void unmap() = 0;

    virtual void flush(DeviceSizeType Offset, DeviceSizeType Size) = 0; // 非一致内存; 其余后端 no-op
    virtual void invalidate(DeviceSizeType Offset, DeviceSizeType Size) = 0;

protected:
    RBuffer() = default;
};

class RImage {
public:
    virtual ~RImage() = default;

    RImage(const RImage &) = delete;

    RImage &operator=(const RImage &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const ImageDescriptor &getDescriptor() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RImage() = default;
};

class RImageView {
public:
    virtual ~RImageView() = default;

    RImageView(const RImageView &) = delete;

    RImageView &operator=(const RImageView &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const ImageViewDescriptor &getDescriptor() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RImage> &getImage() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RImageView() = default;
};

class RSampler {
public:
    virtual ~RSampler() = default;

    RSampler(const RSampler &) = delete;

    RSampler &operator=(const RSampler &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const SamplerDescriptor &getDescriptor() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RSampler() = default;
};

class RShader {
public:
    virtual ~RShader() = default;

    RShader(const RShader &) = delete;

    RShader &operator=(const RShader &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual EShaderStage_t getStage() const noexcept = 0;

    [[nodiscard]] virtual uint64_t getContentHash() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RShader() = default;
};

class RBindGroupLayout {
public:
    virtual ~RBindGroupLayout() = default;

    RBindGroupLayout(const RBindGroupLayout &) = delete;

    RBindGroupLayout &operator=(const RBindGroupLayout &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual std::span<const BindGroupLayoutEntry> getEntries() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RBindGroupLayout() = default;
};

class RBindGroup {
public:
    virtual ~RBindGroup() = default;

    RBindGroup(const RBindGroup &) = delete;

    RBindGroup &operator=(const RBindGroup &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RBindGroupLayout> &getLayout() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RBindGroup() = default;
};

class RPipelineLayout {
public:
    virtual ~RPipelineLayout() = default;

    RPipelineLayout(const RPipelineLayout &) = delete;

    RPipelineLayout &operator=(const RPipelineLayout &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual uint32_t getBindGroupLayoutCount() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RBindGroupLayout> &getBindGroupLayout(uint32_t Index) const = 0;

    [[nodiscard]] virtual bool supportsPushConstants(EShaderStage Stages, uint32_t Offset, uint32_t Size) const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RPipelineLayout() = default;
};

enum class EPipelineType : uint8_t { Graphics, Compute };

class RPipeline {
public:
    virtual ~RPipeline() = default;

    RPipeline(const RPipeline &) = delete;

    RPipeline &operator=(const RPipeline &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual EPipelineType getType() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RPipelineLayout> &getLayout() const noexcept = 0;

    [[nodiscard]] virtual EDynamicStates getDynamicStates() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RPipeline() = default;
};

class RPipelineCache {
public:
    virtual ~RPipelineCache() = default;

    virtual void merge(std::span<const std::shared_ptr<RPipelineCache>> Sources) = 0;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual std::vector<std::byte> serialize() const = 0; // 磁盘层需附加版本头
    [[nodiscard]] virtual bool                   isValid() const noexcept = 0;
};

// 可选对象 (仅 Capabilities.Subpasses): DX11/GL 创建返回 nullptr
class RRenderPass {
public:
    virtual ~RRenderPass() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const RenderPassDescriptor &getDescriptor() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

class RFramebuffer {
public:
    virtual ~RFramebuffer() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RRenderPass> &getRenderPass() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

// RFence: 唯一全后端保证的 CPU-GPU 同步点
//   Vulkan: VkFence | D3D12: ID3D12Fence | D3D11: event query (轮询)
//   GL: glFenceSync | Metal: MTLSharedEvent
//   DX11/GL 上 wait(timeout) 以轮询实现, 引擎应优先 isSignaled()
class RFence {
public:
    virtual ~RFence() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual bool isSignaled() const = 0;

    [[nodiscard]] virtual bool wait(uint64_t TimeoutNanoseconds = InfiniteTimeout) = 0;

    virtual void reset() = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

// RSemaphore: GPU 执行顺序原语; 单队列后端 (DX11/GL) 为空壳 (wait/signal no-op),
// 提交与呈现依赖隐式顺序。CPU 观测一律用 RFence。
class RSemaphore {
public:
    virtual ~RSemaphore() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

class REvent // 仅 Capabilities.Events
{
public:
    virtual ~REvent() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

class RQueryPool // DX11/GL 后端: 池模拟为查询对象数组
{
public:
    virtual ~RQueryPool() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const QueryPoolDescriptor &getDescriptor() const noexcept = 0;

    [[nodiscard]] virtual bool getResults(uint32_t            First,
                                          uint32_t            Count,
                                          std::span<uint64_t> Results,
                                          bool                Wait = false) const = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

// RSwapchain 跨后端语义:
//   Vulkan/D3D12/DX11: getImage(i) = 真实后备缓冲
//   OpenGL: getImage(i) = 引擎渲染目标纹理; present() 时后端 全屏 blit → SwapBuffers
//   acquire 信号量/fence: 单队列后端忽略, 立即 Success; Generation 全后端有效
class RSwapchain {
public:
    virtual ~RSwapchain() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const SwapchainDescriptor &getDescriptor() const noexcept = 0;

    [[nodiscard]] virtual EFormat getFormat() const noexcept = 0;

    [[nodiscard]] virtual EColorSpace getColorSpace() const noexcept = 0;

    [[nodiscard]] virtual uint32_t getImageCount() const noexcept = 0;

    [[nodiscard]] virtual uint64_t getGeneration() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RImage> &getImage(uint32_t Index) const = 0;

    [[nodiscard]] virtual const std::shared_ptr<RImageView> &getImageView(uint32_t Index) const = 0;

    [[nodiscard]] virtual AcquireResult acquireNextImage(const std::shared_ptr<RSemaphore> &SignalSemaphore,
                                                         const std::shared_ptr<RFence> &    SignalFence        = {},
                                                         uint64_t                           TimeoutNanoseconds = InfiniteTimeout) = 0;

    virtual void recreate(uint32_t Width, uint32_t Height) = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

class RQueue // 单队列后端: Graphics/Compute/Copy 请求全部折叠到同一队列
{
public:
    virtual ~RQueue() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual ECommandQueueType getType() const noexcept = 0;

    [[nodiscard]] virtual uint32_t getFamilyIndex() const noexcept = 0; // 旧后端返回 0
    virtual void                   submit(const QueueSubmitDescriptor &Desc) = 0;

    [[nodiscard]] virtual EPresentStatus present(const PresentDescriptor &Desc) = 0;

    virtual void waitIdle() = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;
};

class RCommandList {
public:
    virtual ~RCommandList() = default;

    RCommandList(const RCommandList &) = delete;

    RCommandList &operator=(const RCommandList &) = delete;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual ECommandQueueType getQueueType() const noexcept = 0;

    [[nodiscard]] virtual ECommandListState getState() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

    virtual void begin() = 0;

    virtual void end() = 0;

    virtual void reset() = 0;

    // ---- 同步 ----
    virtual void barriers(std::span<const GlobalBarrier> Global,
                          std::span<const BufferBarrier> Buffers,
                          std::span<const ImageBarrier>  Images) = 0;

    virtual void imageBarriers(std::span<const ImageBarrier> Barriers) {
        barriers({}, {}, Barriers);
    }

    // 事件 (可选): 不支持时返回 false, 整条命令不生效
    [[nodiscard]] virtual bool setEvent(const std::shared_ptr<REvent> &Event, EShaderStage Stage) {
        (void) Event;
        (void) Stage;
        return false;
    }

    [[nodiscard]] virtual bool resetEvent(const std::shared_ptr<REvent> &Event, EShaderStage Stage) {
        (void) Event;
        (void) Stage;
        return false;
    }

    [[nodiscard]] virtual bool waitEvents(std::span<const std::shared_ptr<REvent>> Events,
                                          EShaderStage                             SrcStage,
                                          EShaderStage                             DstStage,
                                          std::span<const GlobalBarrier>           Global  = {},
                                          std::span<const BufferBarrier>           Buffers = {},
                                          std::span<const ImageBarrier>            Images  = {}) {
        (void) Events;
        (void) SrcStage;
        (void) DstStage;
        (void) Global;
        (void) Buffers;
        (void) Images;
        return false;
    }

    // ---- 渲染 (便携核心) ----
    virtual void beginRendering(const RenderingInfo &Info) = 0;

    virtual void endRendering() = 0;

    // ---- 动态状态 (须在管线 DynamicStates 中声明; DX11/GL 自由) ----
    virtual void setViewports(std::span<const Viewport> Viewports) = 0;

    virtual void setScissors(std::span<const RenderArea> Scissors) = 0;

    virtual void setLineWidth(float Width) = 0;

    virtual void setDepthBias(float Constant, float Clamp, float Slope) = 0;

    virtual void setBlendConstants(const std::array<float, 4> &Constants) = 0;

    virtual void setDepthBounds(float Min, float Max) = 0;

    virtual void setStencilCompareMask(uint32_t Front, uint32_t Back) = 0;

    virtual void setStencilWriteMask(uint32_t Front, uint32_t Back) = 0;

    virtual void setStencilReference(uint32_t Front, uint32_t Back) = 0;

    // ---- 绑定 ----
    virtual void pushConstants(const std::shared_ptr<RPipelineLayout> &Layout,
                               EShaderStage                            Stages,
                               uint32_t                                Offset,
                               std::span<const std::byte>              Data) = 0;

    virtual void bindPipeline(const std::shared_ptr<RPipeline> &Pipeline) = 0;

    virtual void bindBindGroups(const std::shared_ptr<RPipelineLayout> &     Layout,
                                uint32_t                                     FirstGroup,
                                std::span<const std::shared_ptr<RBindGroup>> Groups,
                                std::span<const uint32_t>                    DynamicOffsets = {}) = 0;

    virtual void bindVertexBuffers(uint32_t FirstBinding, std::span<const VertexBufferBinding> Bindings) = 0;

    virtual void bindIndexBuffer(const std::shared_ptr<RBuffer> &Buffer, DeviceSizeType Offset, EIndexFormat Format) = 0;

    // ---- 拷贝 / 清除 ----
    virtual void copyBuffer(const std::shared_ptr<RBuffer> &  Src,
                            const std::shared_ptr<RBuffer> &  Dst,
                            std::span<const BufferCopyRegion> Regions) = 0;

    virtual void copyBufferToImage(const std::shared_ptr<RBuffer> &       Src,
                                   const std::shared_ptr<RImage> &        Dst,
                                   std::span<const BufferImageCopyRegion> Regions) = 0;

    virtual void copyImageToBuffer(const std::shared_ptr<RImage> &        Src,
                                   const std::shared_ptr<RBuffer> &       Dst,
                                   std::span<const BufferImageCopyRegion> Regions) = 0;

    virtual void copyImage(const std::shared_ptr<RImage> &  Src,
                           const std::shared_ptr<RImage> &  Dst,
                           std::span<const ImageCopyRegion> Regions) = 0;

    virtual void blitImage(const std::shared_ptr<RImage> &  Src,
                           const std::shared_ptr<RImage> &  Dst,
                           std::span<const ImageBlitRegion> Regions,
                           EFilterMode                      Filter = EFilterMode::Linear) = 0;

    virtual void resolveImage(const std::shared_ptr<RImage> &     Src,
                              const std::shared_ptr<RImage> &     Dst,
                              std::span<const ImageResolveRegion> Regions) = 0;

    [[nodiscard]] virtual bool fillBuffer(const std::shared_ptr<RBuffer> &Buffer,
                                          DeviceSizeType                  Offset,
                                          DeviceSizeType                  Size,
                                          uint32_t                        Value) {
        (void) Buffer;
        (void) Offset;
        (void) Size;
        (void) Value;
        return false;
    } // DX11 无 FillBuffer
    virtual void clearColorImage(const std::shared_ptr<RImage> &        Image,
                                 const ClearColorValue &                Color,
                                 std::span<const ImageSubresourceRange> Ranges) = 0;

    virtual void clearDepthStencilImage(const std::shared_ptr<RImage> &        Image,
                                        const ClearDepthStencilValue &         Value,
                                        std::span<const ImageSubresourceRange> Ranges) = 0;

    // ---- 绘制 / 调度 ----
    virtual void draw(uint32_t VertexCount,
                      uint32_t InstanceCount = 1,
                      uint32_t FirstVertex   = 0,
                      uint32_t FirstInstance = 0) = 0;

    virtual void drawIndexed(uint32_t IndexCount,
                             uint32_t InstanceCount = 1,
                             uint32_t FirstIndex    = 0,
                             int32_t  VertexOffset  = 0,
                             uint32_t FirstInstance = 0) = 0;

    virtual void drawIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) = 0;

    virtual void drawIndexedIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) = 0;

    virtual void dispatch(uint32_t X, uint32_t Y, uint32_t Z) = 0;

    virtual void dispatchIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) = 0;

    // ---- 查询 ----
    virtual void resetQueries(const std::shared_ptr<RQueryPool> &Pool, uint32_t First, uint32_t Count) = 0;

    virtual void beginQuery(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) = 0;

    virtual void endQuery(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) = 0;

    virtual void writeTimestamp(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) = 0;

    [[nodiscard]] virtual bool copyQueryResults(const std::shared_ptr<RQueryPool> &Pool,
                                                uint32_t                           First,
                                                uint32_t                           Count,
                                                const std::shared_ptr<RBuffer> &   Dst,
                                                DeviceSizeType                     Offset,
                                                DeviceSizeType                     Stride) {
        (void) Pool;
        (void) First;
        (void) Count;
        (void) Dst;
        (void) Offset;
        (void) Stride;
        return false;
    }

    // 不支持时引擎回退: getResults(CPU 读回) + 上传

    // ---- 调试 / 二级 (可 no-op) ----
    virtual void beginDebugLabel(std::string_view Name, const std::array<float, 4> &Color = {}) {
        (void) Name;
        (void) Color;
    }

    virtual void insertDebugLabel(std::string_view Name, const std::array<float, 4> &Color = {}) {
        (void) Name;
        (void) Color;
    }

    virtual void endDebugLabel() {
    }

    virtual void executeSecondary(std::span<const std::shared_ptr<RCommandList>> Lists) {
        (void) Lists;
    }

    // 契约: executeSecondary 仅在 beginRendering/endRendering 内合法 (1.0 约束)

protected:
    RCommandList() = default;
};

class RTransientHeap // 仅 Capabilities.MemoryAliasing
{
public:
    virtual ~RTransientHeap() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual DeviceSizeType getSize() const noexcept = 0;

    [[nodiscard]] virtual std::optional<DeviceSizeType> suballocate(DeviceSizeType Size, DeviceSizeType Alignment) = 0;

    virtual void releaseSuballocation(DeviceSizeType Offset, DeviceSizeType Size) = 0;

    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

protected:
    RTransientHeap() = default;
};

class RTexture {
public:
    virtual ~RTexture() = default;

    [[nodiscard]] virtual RDevice &getDevice() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RImage> &getImage() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RImageView> &getImageView() const noexcept = 0;

    [[nodiscard]] virtual const std::shared_ptr<RSampler> &getSampler() const noexcept = 0;

    [[nodiscard]] virtual bool isValid() const noexcept = 0;

protected:
    RTexture() = default;
};

class RDevice {
public:
    virtual ~RDevice() = default;

    // ---- 资源 ----
    virtual std::shared_ptr<RBuffer> createBuffer(const BufferDescriptor &Desc) = 0;

    virtual std::shared_ptr<RImage> createImage(const ImageDescriptor &Desc) = 0;

    virtual std::shared_ptr<RImageView> createImageView(const ImageViewDescriptor &Desc) = 0;

    virtual std::shared_ptr<RSampler> createSampler(const SamplerDescriptor &Desc = {}) = 0;

    virtual std::shared_ptr<RTexture> createTexture(const TextureDescriptor &Desc) = 0;

    virtual std::shared_ptr<RShader> createShader(const ShaderDescriptor &Desc) = 0;

    // 显存别名 (可选): 不支持返回 nullptr, 引擎回退逐资源创建
    virtual std::shared_ptr<RTransientHeap> createTransientHeap(const TransientHeapDescriptor &Desc) {
        (void) Desc;
        return {};
    }

    virtual std::shared_ptr<RBuffer> createPlacedBuffer(const BufferDescriptor &               Desc,
                                                        const std::shared_ptr<RTransientHeap> &Heap,
                                                        DeviceSizeType                         Offset) {
        (void) Desc;
        (void) Heap;
        (void) Offset;
        return {};
    }

    virtual std::shared_ptr<RImage> createPlacedImage(const ImageDescriptor &                Desc,
                                                      const std::shared_ptr<RTransientHeap> &Heap,
                                                      DeviceSizeType                         Offset) {
        (void) Desc;
        (void) Heap;
        (void) Offset;
        return {};
    }

    // ---- 绑定 / 管线 / Pass ----
    virtual std::shared_ptr<RBindGroupLayout> createBindGroupLayout(const BindGroupLayoutDescriptor &Desc) = 0;

    virtual std::shared_ptr<RBindGroup> createBindGroup(const BindGroupDescriptor &Desc) = 0;

    virtual std::shared_ptr<RPipelineLayout> createPipelineLayout(const PipelineLayoutDescriptor &Desc) = 0;

    virtual std::shared_ptr<RPipelineCache> createPipelineCache(const PipelineCacheDescriptor &Desc = {}) {
        (void) Desc;
        return {};
    }

    virtual std::shared_ptr<RPipeline> createGraphicsPipeline(const GraphicsPipelineDescriptor &Desc) = 0;

    virtual std::shared_ptr<RPipeline> createComputePipeline(const ComputePipelineDescriptor &Desc) = 0;

    // 可选 subpass 对象 (仅 Capabilities.Subpasses): DX11/GL 返回 nullptr
    virtual std::shared_ptr<RRenderPass> createRenderPass(const RenderPassDescriptor &Desc) {
        (void) Desc;
        return {};
    }

    virtual std::shared_ptr<RFramebuffer> createFramebuffer(const FramebufferDescriptor &Desc) {
        (void) Desc;
        return {};
    }

    // ---- 同步 ----
    virtual std::shared_ptr<RFence> createFence(bool Signaled = false) = 0;

    virtual std::shared_ptr<RSemaphore> createSemaphore() = 0;

    virtual std::shared_ptr<REvent> createEvent() {
        return {};
    }

    [[nodiscard]] virtual bool deferRelease(std::shared_ptr<void> Resource, const std::shared_ptr<RFence> &Fence) = 0;

    virtual void collectDeferredReleases() = 0;

    // ---- 执行 / 查询 / 呈现 ----
    virtual std::shared_ptr<RCommandList> createCommandList(const CommandListDescriptor &Desc = {}) = 0;

    virtual std::shared_ptr<RQueue> getQueue(ECommandQueueType Type, uint32_t Index = 0) = 0;

    virtual std::shared_ptr<RQueryPool> createQueryPool(const QueryPoolDescriptor &Desc) = 0;

    virtual std::shared_ptr<RSwapchain> createSwapchain(const SwapchainDescriptor &Desc) = 0;

    [[nodiscard]] virtual std::optional<SwapchainCapabilities> getSwapchainCapabilities() const = 0;

    virtual void waitIdle() = 0;

    [[nodiscard]] virtual EDeviceStatus getStatus() const noexcept = 0;

    [[nodiscard]] virtual const DeviceLimits &getLimits() const noexcept = 0;

    [[nodiscard]] virtual const DeviceFeatures &getFeatures() const noexcept = 0;

    [[nodiscard]] virtual const BackendCapabilities &getCapabilities() const noexcept = 0;

    [[nodiscard]] virtual const AdapterInfo &getAdapterInfo() const noexcept = 0;

    [[nodiscard]] virtual void *getNativeHandle() const = 0;
};

class IRHI {
public:
    virtual ~IRHI() = default;

    virtual void               initialize(const void* NativeWindowHandle) = 0; // HWND/X11/Wayland/ANativeWindow
    [[nodiscard]] virtual bool isInitialized() const noexcept = 0;

    [[nodiscard]] virtual ESupportedBackendAPI getBackendAPI() const = 0;

    // 编码: 100=Vulkan1.0 110=D3D11.0 114=D3D11.4 120=D3D12 330=GL3.3 460=GL4.6 130=Vulkan1.3 ...
    [[nodiscard]] virtual uint32_t getBackendVersion() const = 0;

    [[nodiscard]] virtual std::span<const AdapterInfo> getAdapters() const = 0; // GL 后端恒为 1 个
    virtual std::shared_ptr<RDevice>                   createDevice(uint32_t AdapterIndex, const DeviceRequirements &Requirements = {}) = 0;

    // 必备项不满足 → nullptr; 引擎据此禁用功能或换后端/版本
};

std::unique_ptr<IRHI> CreateVulkanRHI();
} // namespace pictor::rhi
