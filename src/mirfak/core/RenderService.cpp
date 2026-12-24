// RenderService.cpp — 渲染服务门面(实时路径)实现
// ============================================================================
//
// W4 线程模型: 游戏线程只投递帧包(submitFrame, 非阻塞), 专用渲染线程
// (RenderThread)执行 recordFrame 一帧全流程:
//   0. 帧首消费 resize 请求 → RhiSystem::onResize(内部 waitIdle +
//      enqueueResize 在 RhiThread; 渲染线程是唯一录制者, 调用安全);
//   1. RhiSystem 未初始化 → Skipped; 设备状态 != Ready → DeviceLost(预检,
//      在 beginFrame 之前);
//   2. System.beginFrame() 取得槽位 {Index, ImageIndex, Generation}(槽位
//      fence 等待 + acquire 由 RhiSystem/提交线程完成); 无槽位 → Skipped
//      (交换链过期, 引擎层走 enqueueResize 重建);
//   3. 取槽位命令列表与交换链; UploadManager 按槽位重置游标;
//   4. 帧首维护: Scene.drainCommands()(W2 命令流, 空队列零成本)+ Material
//      applyPending(W5 待定参数落地)+ 设置快照比对(版本不一致 →
//      Graph->setSettings);
//   5. FramePacket.Submission move 进 RenderScene 投影;
//   6. 构图: RDG + FrameView(backbuffer 导入由 SceneRenderGraph::build 内部
//      完成 —— 见该文件头注释, 本服务不再 createTexture); Graph.build →
//      compile(RdgCache) → Executor.execute;
//   7. 呈现屏障 ColorAttachment → Present; CommandList.end; releaseTransient;
//      异常路径 CommandList.reset() 后重录最小恢复列表(Undefined→Present
//      屏障)保持"槽位必提交 + 提交列表必 Executable"不变量(评审修复
//      2026-12-24, 详见 catch 块注释);
//   8. System.submitFrame(Slot)(列表所有权随槽位流转, 本函数不持留 CommandList);
//   9. 状态经 RenderThread::LastStatus 原子回传(lastFrameStatus)。
//
// 时间戳(copyQueryResults 异步读回): 可选 RQueryPool(Count = 2 ×
// FramesInFlight = RhiSystem 槽位数(initialize 以 System.framesInFlight()
// 对齐, 评审修复 2026-12-24), 每槽位帧首/帧尾各写一次)+ 每槽位一个
// GPUToCPU 读回缓冲(2 × uint64, TransferDst)。每槽位两条独立在途标志: PoolPending
// (查询池持有上一帧时间戳, 待复制)/ BufferPending(读回缓冲持有已执行的
// 复制, 待 CPU 读取)。每次复用槽位(其 fence 已退休, GPU 已执行完该帧):
//   ① CPU map 读回缓冲(上一轮复制随 fence 退休已完成)→ 差值 ×
//     timestampPeriod 存入最近值;
//   ② 录制 copyQueryResults(上一帧 2 个时间戳 → 读回缓冲)——必须先在命令
//     流中 copy 再 resetQueries, 否则复制读到的是复位值;
//   ③ reset + 写本帧帧首/帧尾。
// 每个查询只被 copyQueryResults 读一次, 不再走 vkGetQueryPoolResults,
// 消除 VUID-vkGetQueryPoolResults-None-09401; 槽位首轮由两标志均为 false
// 天然跳过读回(取代 v1 的首轮跳过掩码)。设备不支持(池/读回缓冲创建失败、
// TimestampValidBits=0、copyQueryResults 不支持)或设备丢失时
// lastGpuFrameTimeNs 降级 nullopt。
// 线程契约: 槽位状态/时间戳状态/Graph/Executor/Scene/Backend 仅渲染线程
// (recordFrame)访问; LastGpuFrameTimeNs/HasGpuFrameTime 为原子对(写于渲染
// 线程: 先 release 存值再置标志; 读可跨线程: acquire 读标志后读值 ——
// 遥测值允许陈旧; 评审修复 2026-12-24: 原 std::optional<double> 跨线程
// 读写是形式化 UB)。Impl::Settings 为游戏线程侧副本
// (setSettings/settings/submitFrame 快照读写), Impl::AppliedSettings 为
// 渲染线程已应用版本 —— 两副本分工, 无共享写。
//
// 注意 submitFrame 语义: 列表所有权随槽位流转, 录制完即提交; 不要持留 CommandList
// 引用 —— 本实现所有命令列表使用均在 System.submitFrame 之前完成。

#include <mirfak/core/RenderService.hpp>

#include <mirfak/core/FramePacket.hpp>
#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/TextureRegistry.hpp>
#include <mirfak/core/RenderThread.hpp>
#include <mirfak/core/UploadManager.hpp>
#include <mirfak/render/SceneRenderGraph.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/shaders/ShaderLibrary.hpp>
#include <mirfak/ui/UI.hpp>
#include <mirfak/ui/UIRenderer.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <exception>
#include <memory>
#include <utility>
#include <vector>

namespace pictor::mirfak {

DECLARE_LOG_CATEGORY(LogRenderService, "#8E44AD");

// 着色器热重载轮询间隔(帧): ShaderDir 非空时每 60 帧比对一次目录 mtime。
constexpr uint32_t HotReloadPollIntervalFrames = 60;

namespace {
// GPU 时间戳异步读回的每槽位状态(copyQueryResults 路径, 详见文件头注释):
// PoolPending / BufferPending 两条在途标志独立推进; 槽位首轮两者均为
// false, 天然跳过读回与复制。仅渲染线程(recordFrame)访问。
struct TimestampSlotState
{
    std::shared_ptr<rhi::RBuffer> Readback;          // 2 × uint64(GPUToCPU + TransferDst)
    bool                          PoolPending{false};   // 查询池持有上一帧时间戳, 待复制
    bool                          BufferPending{false}; // 读回缓冲持有已执行复制, 待 CPU 读取
};
} // namespace

struct RenderService::Impl
{
    RenderSettings                        Settings;
    std::unique_ptr<RenderBackend>        Backend;
    scene::RenderScene                    Scene;
    rdg::RdgCache                         GraphCache;
    std::unique_ptr<render::SceneRenderGraph> Graph;
    std::unique_ptr<rdg::RdgExecutor>        Executor;   // 持久化: 瞬态堆跨帧复用

    // ---- W4 独立渲染线程 ----
    // Thread: 帧包三槽轮转队列 + 录制线程(生命周期随 Impl; start/stop 幂等)。
    // Settings 为游戏线程侧副本(setSettings/submitFrame 快照读写), AppliedSettings
    // 为渲染线程已应用版本(initialize 时初始化, 渲染线程帧首经帧包快照比对更新)。
    std::unique_ptr<RenderThread> Thread;
    RenderSettings                AppliedSettings;

    // ---- GPU 时间戳(copyQueryResults 异步读回, 可选路径) ----
    std::shared_ptr<rhi::RQueryPool> TimestampPool;
    std::vector<TimestampSlotState>  TimestampSlots;   // 与 RhiSystem 槽位数对齐
    bool                             TimestampsSupported{false};
    double                           TimestampPeriodNs{0.0};   // 每 tick 纳秒数
    uint64_t                         TimestampTickMask{~0ull}; // timestampValidBits 掩码(防计数器环绕)
    // 评审修复(2026-12-24): 原 std::optional<double> 跨线程读写是形式化 UB
    // —— 改为"值 + 有效标志"原子对: 写(渲染线程)先 release 存值再置标志,
    // 读(任意线程)acquire 读标志后读值(遥测值, 允许陈旧)。
    std::atomic<double>              LastGpuFrameTimeNs{0.0};
    std::atomic<bool>                HasGpuFrameTime{false};
    // 线程契约: TimestampSlots/TimestampsSupported 仅渲染线程(recordFrame)
    // 访问; LastGpuFrameTimeNs/HasGpuFrameTime 写于渲染线程、可跨线程读取。
    // W4 起随录制逻辑整体位于渲染线程。

    // ---- 着色器热重载轮询计数(帧首触发; 与录制线程串行) ----
    uint32_t HotReloadFrameCounter{0};
};

RenderService::RenderService()
    // 注: 成员 Impl 与嵌套类型 Impl 同名(头文件契约冻结), 经 decltype 取类型。
    : Impl(std::make_unique<decltype(Impl)::element_type>())
{
}

RenderService::~RenderService()
{
    shutdown();
}

RenderService& RenderService::self() noexcept
{
    static RenderService Instance;
    return Instance;
}

bool RenderService::initialize(RenderSettings const& InSettings)
{
    auto& System = rhi::RhiSystem::self();
    if (!System.isInitialized()) {
        LOG_ERROR(LogRenderService, "initialize 失败: RhiSystem 未初始化");
        return false;
    }
    try {
        Impl->Settings = InSettings;

        // ---- 评审修复(2026-12-24): 槽位数以 RhiSystem 为唯一权威 ----
        // 全部按槽位 ring 的子系统(RenderBackend 上传/UI、RdgExecutor 瞬态
        // 堆、时间戳池/读回槽)必须与 RhiSystem::framesInFlight() 对齐 ——
        // 若消费 Settings.MaxFramesInFlight 而两者不一致, recordFrame 的
        // Slot->Index 取模会落在未分配的 ring 之外或 ring 内错位, 构成显存
        // 踩踏(越界写/复用错误槽位的在途缓冲)。此后 recordFrame 中上传/UI/
        // 时间戳槽位的取模在构造上自洽(恒为直通), 保留为防御性冗余。
        uint32_t const FramesInFlight = System.framesInFlight();
        if (InSettings.MaxFramesInFlight != FramesInFlight) {
            LOG_WARNING(LogRenderService,
                        "MaxFramesInFlight({}) 与 RhiSystem 槽位数({}) 不一致 —— 全部子系统按 "
                        "RhiSystem 对齐, 设置值被忽略(否则槽位取模错位 → 显存踩踏)",
                        InSettings.MaxFramesInFlight, FramesInFlight);
            assert(false && "RenderSettings::MaxFramesInFlight 必须与 RhiSystem 槽位数一致(initialize 校验)");
        }

        // 设备侧缓存集(上传/着色器/材质/网格/UI)。
        Impl->Backend = std::make_unique<RenderBackend>(System.device(), FramesInFlight);

        // W5: 装配期启用材质待定参数通道 —— 此后创建的实例 set* 仅入队,
        // 帧首 applyPending 落地(线程归属契约见 Material.hpp)。
        Impl->Backend->materials().enablePendingChannel();

        // GPU 时间戳(copyQueryResults 异步读回, 可选): 查询池每槽位 2 个
        // (帧首/帧尾), 共 2 × FramesInFlight(RhiSystem 槽位数); 每槽位一个
        // 2 × uint64 读回缓冲。GPUToCPU 后端映射为 HostVisible|HostCoherent
        // (优先 HostCached, 持久映射); TransferDst 满足
        // vkCmdCopyQueryPoolResults 目标缓冲要求(VK_BUFFER_USAGE_TRANSFER_
        // DST_BIT)。槽位数组无条件分配(≥1), 使 recordFrame 的取模索引在
        // "不支持"降级路径下依旧安全。
        Impl->TimestampSlots.resize(std::max(1u, FramesInFlight));

        rhi::QueryPoolDescriptor QueryDesc;
        QueryDesc.Type = rhi::EQueryType::Timestamp;
        QueryDesc.Count = std::max(2u, FramesInFlight * 2);
        QueryDesc.DebugName = "frame_timestamps";
        Impl->TimestampPool = System.device().createQueryPool(QueryDesc);

        rhi::DeviceLimits const& Limits = System.device().getLimits();
        if (Impl->TimestampPool && Limits.TimestampValidBits > 0 && Limits.TimestampPeriodNanoseconds > 0.0) {
            bool BuffersOk = true;
            for (TimestampSlotState& Slot : Impl->TimestampSlots) {
                rhi::BufferDescriptor Desc;
                Desc.Size = 2 * sizeof(uint64_t);
                Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferDst);
                Desc.MemoryUsage = rhi::EMemoryUsage::GPUToCPU;
                Desc.DebugName = "frame_timestamp_readback";
                Slot.Readback = System.device().createBuffer(Desc);
                if (!Slot.Readback) {
                    BuffersOk = false;
                    break;
                }
            }
            if (BuffersOk) {
                Impl->TimestampsSupported = true;
                Impl->TimestampPeriodNs = Limits.TimestampPeriodNanoseconds;
                // 时间戳计数器按 timestampValidBits 环绕(VulkanDevice::
                // populateLimits 已钳制到 ≤ 64): 差值按掩码取模, 防跨环绕
                // 出现天文数字的帧时。
                uint32_t const Bits = Limits.TimestampValidBits;
                Impl->TimestampTickMask = (Bits >= 64) ? ~0ull : ((1ull << Bits) - 1ull);
            } else {
                for (TimestampSlotState& Slot : Impl->TimestampSlots) {
                    Slot.Readback.reset();
                }
                Impl->TimestampPool.reset();   // 视为不支持
            }
        }

        Impl->Graph = std::make_unique<render::SceneRenderGraph>(*Impl->Backend);
        // 瞬态堆按 FramesInFlight(RhiSystem 槽位数)每槽位独立(P0-4 跨帧别名闭环)。
        Impl->Executor = std::make_unique<rdg::RdgExecutor>(Impl->Backend->device(),
                                                            FramesInFlight);
        Impl->Graph->setSettings(Impl->Settings);
        // 评审修复(2026-12-23): 阴影白图改为"装配期预创建资源 + 首帧命令流
        // 内录制上传"(SceneRenderGraph::preflightDeviceResources →
        // WhiteUploadPass), 任何线程都不再直提提交 —— 消除与 RhiThread 帧
        // 提交并发使用 VkQueue 的校验层 THREADING ERROR.
        if (!Impl->Graph->preflightDeviceResources()) {
            LOG_WARNING(LogRenderService, "阴影白图预置失败(退回 build 期兜底创建)");
        }
        // 渲染线程已应用版本: 线程启动前由主线程初始化(之后仅渲染线程读写)。
        Impl->AppliedSettings = Impl->Settings;
        return true;
    } catch (std::exception const& E) {
        LOG_ERROR(LogRenderService, "initialize 失败: {}", E.what());
        Impl->Graph.reset();
        Impl->Executor.reset();          // 瞬态堆释放先于设备侧缓存
        Impl->Backend.reset();
        Impl->TimestampPool.reset();
        Impl->TimestampSlots.clear();
        return false;
    }
}

void RenderService::shutdown() noexcept
{
    // W4: 先停渲染线程(哨兵 → join, 之后无新录制、无并发 GPU 访问), 再逆序
    // 释放: Graph 持 Backend 指针, 须先于 Backend; 执行器瞬态堆须在设备销毁
    // (RhiSystem::shutdown)前释放, 否则 64MB 堆滞留到进程退出, 触发
    // vkDestroyDevice 泄漏校验与加载器析构断言。
    stopRenderThread();
    Impl->Graph.reset();
    Impl->Executor.reset();
    Impl->Backend.reset();
    Impl->TimestampPool.reset();
    Impl->TimestampSlots.clear();
    Impl->GraphCache.clear();
    Impl->HasGpuFrameTime.store(false, std::memory_order_release);
}

bool RenderService::isInitialized() const noexcept
{
    return Impl->Backend != nullptr && rhi::RhiSystem::self().isInitialized();
}

EFrameStatus RenderService::recordFrame(FramePacket Packet)
{
    auto& System = rhi::RhiSystem::self();

    // ---- 帧首: resize 消费(游戏线程 enqueueResize → 本线程调 onResize) ----
    // onResize 内部 waitIdle + enqueueResize 在 RhiThread; 渲染线程是唯一
    // 录制者, 调用安全。重建完成后下一帧 beginFrame 自然拿到新尺寸。
    if (Impl->Thread) {
        if (auto Resize = Impl->Thread->takeResizeRequest()) {
            LOG_INFO(LogRenderService, "渲染线程消费 resize: {}x{}", Resize->first, Resize->second);
            System.onResize(Resize->first, Resize->second);
        }
    }

    // ---- 预检(在 beginFrame 之前; 评审修复 2026-12-24 合并交换链检查) ----
    // 空交换链与未初始化/缓存缺失同归 Skipped。此前交换链空检查位于
    // beginFrame 之后 —— 槽位消费后早退破坏"槽位必提交"不变量(该槽位
    // 提交确认标志已被清除, 下一轮 waitSlotCommitted 5s 超时, 槽位永久
    // 卡死), 故前移至此。
    if (!System.isInitialized() || !Impl->Backend || !Impl->Graph || !Impl->Executor
        || !System.swapchain()) {
        return EFrameStatus::Skipped;
    }

    // 设备状态预检(在 beginFrame 之前查一次)。
    if (System.device().getStatus() != rhi::EDeviceStatus::Ready) {
        return EFrameStatus::DeviceLost;
    }

    // ---- 着色器热重载轮询(帧首, 在 beginFrame 之前) ----
    // ShaderDir 非空时每 60 帧比对目录 mtime; 有变化才重载模块。
    // 读取渲染线程已应用版本(AppliedSettings), 避免与游戏线程侧 Settings
    // 副本的跨线程读写。
    // fence 传 nullptr: RhiSystem 槽位 fence 未对外暴露, 旧模块直接析构 ——
    // 当前引擎线程模型下安全(录制线程串行 + Vulkan 管线不引用模块, 风险
    // 说明见 ShaderLibrary.cpp 文件头注释)。
    if (!Impl->AppliedSettings.ShaderDir.empty()
        && ++Impl->HotReloadFrameCounter >= HotReloadPollIntervalFrames) {
        Impl->HotReloadFrameCounter = 0;
        if (Impl->Backend->shaders().pollHotReload(System.device(),
                                                   Impl->AppliedSettings.ShaderDir, nullptr)) {
            LOG_INFO(LogRenderService, "着色器热重载: 检测到 .spv 变更并已重建模块");
            // 评审修复: 管线失效 —— 已建管线仍引用旧模块, 仅换 ShaderLibrary
            // 缓存中的模块不会影响在用的管线(热重载形同无效)。重置场景帧图
            // 与 UI 渲染器的 ensure*Pipeline 缓存与布局, 下一帧按需用新模块重建。
            Impl->Graph->invalidatePipelines();
            Impl->Backend->ui().invalidatePipelines();
        }
    }

    // 槽位: fence 等待 + acquire(失败即交换链过期, 引擎层重建后重试)。
    std::optional<rhi::RhiSystem::FrameSlot> const Slot = System.beginFrame();
    if (!Slot) {
        return EFrameStatus::Skipped;
    }

    std::shared_ptr<rhi::RSwapchain> const Swapchain = System.swapchain();
    std::shared_ptr<rhi::RCommandList> CommandList = System.commandList(Slot->Index);
    if (!CommandList) {
        // 评审修复: RhiSystem::beginFrame 契约保证返回槽位时列表必非空
        // (beginFrame 内部对空列表返回 nullopt 且不消费槽位), 此路径理论
        // 不可达; 若命中说明槽位表已被破坏(设备状态异常)—— DeviceLost 是
        // 唯一合理归类: 引擎层据此整体重建, 槽位/确认标志随设备重建重置。
        LOG_ERROR(LogRenderService, "beginFrame 返回槽位但命令列表为空(契约违背), 归类 DeviceLost");
        return EFrameStatus::DeviceLost;
    }

    // 上传槽位: 内部槽位数 = FramesInFlight(initialize 已与 RhiSystem 对齐,
    // 评审修复 2026-12-24), 取模在构造上自洽(恒为直通), 保留为防御性冗余。
    Impl->Backend->uploads().beginFrame(Slot->Index % Impl->Backend->uploads().frameSlots());
    // UI 槽位 ring: 与上传槽位同取模; prepare/record/drain 共用该索引(P0-3)。
    Impl->Backend->ui().setFrameSlot(Slot->Index % Impl->Backend->ui().frameSlots());

    // W5: 帧首落地材质待定参数(游戏线程入队 → 本线程排空标 Dirty)。
    Impl->Backend->materials().applyPending();

    // W2: 命令流帧首唯一同步点(游戏线程 MeshRenderProxy → 槽位表/BVH/变换页;
    // 空队列零成本)。帧内约定顺序见 RenderScene.hpp 文件头注释。
    Impl->Scene.drainCommands();

    // 设置比对: 游戏线程 setSettings 只更新门面副本, 随帧包快照传递; 渲染
    // 线程帧首与已应用版本比对, 不一致 → Graph->setSettings(既有版本失效
    // 重编路径)。渲染线程启动前由 initialize 预置 AppliedSettings。
    if (Packet.SettingsSnapshot.Version != Impl->AppliedSettings.Version) {
        Impl->Graph->setSettings(Packet.SettingsSnapshot);
        Impl->AppliedSettings = Packet.SettingsSnapshot;
    }

    // 时间戳槽位索引(与上传槽位同取模; 评审修复 2026-12-24: TimestampSlots
    // 已按 RhiSystem 槽位数分配, 取模在构造上自洽(恒为直通), 保留为防御性
    // 冗余)+ 帧初状态快照: 异常路径 CommandList->reset() 后已录制
    // 的复制/复位/写入全部作废, 查询池与读回缓冲内容维持本帧录制前状态,
    // 回滚快照即保持一致。声明在 try 外供 catch 使用。
    uint32_t const TimestampSlotIndex = Slot->Index % static_cast<uint32_t>(Impl->TimestampSlots.size());
    uint32_t const QueryBase = TimestampSlotIndex * 2;   // 每槽位帧首/帧尾两个索引
    bool TimestampHadBuffer = false;
    bool TimestampHadPool = false;
    if (Impl->TimestampsSupported && Impl->TimestampPool) {
        TimestampSlotState const& TS = Impl->TimestampSlots[TimestampSlotIndex];
        TimestampHadBuffer = TS.BufferPending;
        TimestampHadPool = TS.PoolPending;
    }

    // 场景投影: 帧包独占(move 自队列), 直接 move 消费(渲染线程安全持有)。
    Impl->Scene.apply(std::move(Packet.Submission));

    try {
        rdg::RDG G("frame");

        // 帧视图: backbuffer 导入由 SceneRenderGraph::build 内部完成,
        // 本服务只提供交换链图像与视图(约定见 SceneRenderGraph.cpp)。
        render::FrameView View;
        View.Width = System.swapchainWidth();
        View.Height = System.swapchainHeight();
        // DPI 逻辑/像素换算(P1-1): 游戏线程每帧经 setUILogicalSize /
        // setUIDpiScale 写入设置副本, 随帧包快照传到这里。逻辑尺寸未设置时
        // 按像素/DpiScale 推断(兼容 DPI=1 旧约定); resize 当帧若逻辑尺寸与
        // 像素/DpiScale 偏差超过 1px(平台窗口已更新而逻辑尺寸尚未同步的
        // 过渡帧), 按 DpiScale 自愈重算, 避免整帧投影/scissor 错位(P1-2②)。
        float const DpiScale = Packet.SettingsSnapshot.UIDpiScale > 0.0f
                                   ? Packet.SettingsSnapshot.UIDpiScale
                                   : 1.0f;
        auto const SanitizeLogical = [DpiScale](uint32_t Logical, uint32_t Pixel) -> uint32_t {
            float const Expected = static_cast<float>(Pixel) / DpiScale;
            if (Logical == 0) {
                return std::max(1u, static_cast<uint32_t>(std::lround(Expected)));
            }
            float const Delta = static_cast<float>(Logical) - Expected;
            if (Delta < -1.0f || Delta > 1.0f) {
                return std::max(1u, static_cast<uint32_t>(std::lround(Expected)));
            }
            return Logical;
        };
        View.LogicalWidth = SanitizeLogical(Packet.SettingsSnapshot.UILogicalWidth, View.Width);
        View.LogicalHeight = SanitizeLogical(Packet.SettingsSnapshot.UILogicalHeight, View.Height);
        View.DpiScale = DpiScale;
        View.BackbufferFormat = Swapchain->getFormat();
        View.BackbufferImage = Swapchain->getImage(Slot->ImageIndex);
        View.BackbufferView = Swapchain->getImageView(Slot->ImageIndex);
        View.ClearBackbuffer = true;
        // 清屏色取场景天空回落色(时间系统驱动的昼夜天空; 缺省保持旧值)。
        {
            infra::LinearColor3D const SkyColor = Impl->Scene.sky().FallbackColor;
            View.ClearColor = rhi::ClearColorValue{SkyColor.r(), SkyColor.g(), SkyColor.b(), 1.0f};
        }
        View.FrameSlot = Slot->Index;
        View.FrameIndex = static_cast<uint32_t>(Packet.FrameNumber);
        // 帧时钟通道(W6-1): 游戏线程随帧包传入(太阳/雨滴的时间源)。
        View.TimeSeconds = Packet.TimeSeconds;
        View.DeltaSeconds = Packet.DeltaSeconds;
        // W4 多视图参数化: 主帧以场景相机填充 FrameView(SceneCapture/3DView
        // 子图将传入自己的相机)。
        View.Camera = Impl->Scene.camera();

        // UI: 多列表整体交给 SceneRenderGraph(内部经 UIRenderer::prepare(span)
        // 合并; ReuseUIBuffers = 所有列表 !Changed 由 build 内部判定)。
        // 调试绘制: 场景数据的一部分(Game 提供), 空列表时调试 pass 自动跳过
        Impl->Graph->build(G, View, Impl->Scene, &Impl->Scene.debugLines(),
                           Packet.HasUI ? &Packet.Ui : nullptr);

        rdg::RdgPlan Plan = G.compile(Impl->GraphCache);
        rdg::ExecContext Ctx;

        CommandList->begin();

        // UI 纹理命令队列帧首消费(P0-1/P1-5/P1-6): 主线程投递的纹理创建/
        // 更新/销毁与白图上传在此落地 —— 全部 GPU 对象创建收敛到渲染线程,
        // 上传录制进本帧命令流(渲染通道外), 无独立提交与 fence 等待。
        Impl->Backend->ui().drainTextureCommands(*CommandList);
        // 场景纹理注册表(材质贴图等; 与 UI 纹理通道同契约)帧首消费。
        Impl->Backend->textures().drain(*CommandList, Slot->Index);

        // RDG 瞬态堆槽位切换 + 跨帧别名屏障(P0-4): 必须在本帧任何瞬态资源
        // 使用(execute)之前。
        Impl->Executor->beginFrame(Slot->Index, *CommandList);

        // ---- GPU 时间戳(copyQueryResults 异步读回) ----
        // 每槽位两条独立在途标志(见文件头注释), 每次复用槽位依次:
        //   ① BufferPending → CPU map 读回缓冲(该复制随上一轮同槽位提交
        //     执行, fence 退休已保证 GPU 写完成; 本帧命令列表尚未提交,
        //      读回早于本帧录制的下一次 GPU 写, 无读写重叠);
        //   ② PoolPending → 录制 copyQueryResults(上一帧 2 个时间戳 →
        //      读回缓冲), 必须先 copy 再 resetQueries, 否则复制读到复位值;
        //   ③ resetQueries + writeTimestamp(帧首)。
        // 每个查询只被 copyQueryResults 读一次(vkCmdCopyQueryPoolResults
        // 语义), 不再走 vkGetQueryPoolResults —— 消除
        // VUID-vkGetQueryPoolResults-None-09401; 槽位首轮两标志均为 false,
        // 天然跳过读回与复制(v1 的首轮跳过掩码已移除)。
        if (Impl->TimestampsSupported && Impl->TimestampPool) {
            TimestampSlotState& TS = Impl->TimestampSlots[TimestampSlotIndex];

            // ① CPU 读回上一轮复制。
            if (TS.BufferPending) {
                double ElapsedNs = 0.0;
                bool  ReadOk = false;
                if (TS.Readback) {
                    void* Ptr = TS.Readback->map();
                    if (Ptr != nullptr) {
                        // 非 HostCoherent 内存须先 invalidate(GPUToCPU 实际
                        // 为 HostVisible|HostCoherent, invalidate 是 no-op,
                        // 此处为后端回退路径的防御)。
                        TS.Readback->invalidate(0, 2 * sizeof(uint64_t));
                        auto const* Values = static_cast<uint64_t const*>(Ptr);
                        // 计数器按 timestampValidBits 环绕: 掩码取模差。
                        uint64_t const Delta = (Values[1] - Values[0]) & Impl->TimestampTickMask;
                        ElapsedNs = static_cast<double>(Delta) * Impl->TimestampPeriodNs;
                        TS.Readback->unmap();
                        ReadOk = true;
                    }
                }
                if (ReadOk) {
                    // 评审修复(2026-12-24): 先 release 存值再置标志 —— 读侧
                    // acquire 读标志后读值, 原子对消除跨线程读写的形式化 UB。
                    Impl->LastGpuFrameTimeNs.store(ElapsedNs, std::memory_order_release);
                    Impl->HasGpuFrameTime.store(true, std::memory_order_release);
                }
                TS.BufferPending = false;
            }

            // ② 录制复制: 上一帧时间戳 → 读回缓冲(先 copy 后 reset)。
            if (TS.PoolPending) {
                if (!TS.Readback ||
                    !CommandList->copyQueryResults(Impl->TimestampPool, QueryBase, 2, TS.Readback,
                                                   0, sizeof(uint64_t))) {
                    // 后端不支持 copyQueryResults: 整体降级为 nullopt(不崩溃)。
                    Impl->TimestampsSupported = false;
                    Impl->HasGpuFrameTime.store(false, std::memory_order_release);
                } else {
                    TS.BufferPending = true;
                }
                TS.PoolPending = false;
            }

            // ③ 本帧查询复位 + 帧首时间戳。
            if (Impl->TimestampsSupported) {
                CommandList->resetQueries(Impl->TimestampPool, QueryBase, 2);
                CommandList->writeTimestamp(Impl->TimestampPool, QueryBase);   // 帧首
            }
        }

        Impl->Executor->execute(Plan, *CommandList, Ctx);

        if (Impl->TimestampsSupported && Impl->TimestampPool) {
            CommandList->writeTimestamp(Impl->TimestampPool, QueryBase + 1);   // 帧尾
        }

        // 呈现屏障: RDG 末态 ColorAttachment → Present。
        rhi::ImageBarrier Present;
        Present.Image = Swapchain->getImage(Slot->ImageIndex);
        Present.Before = rhi::EResourceState::ColorAttachment;
        Present.After = rhi::EResourceState::Present;
        std::array<rhi::ImageBarrier, 1> const PresentBarrier{Present};
        CommandList->imageBarriers(PresentBarrier);

        CommandList->end();
        // 本帧帧首/帧尾时间戳已写入查询池: 下一轮复用槽位时 copyQueryResults
        // 读走(仅录制成功路径设置 —— 异常路径查询池内容未变, 由快照回滚)。
        if (Impl->TimestampsSupported && Impl->TimestampPool) {
            Impl->TimestampSlots[TimestampSlotIndex].PoolPending = true;
        }
        Impl->Executor->releaseTransient();
    } catch (std::exception const& E) {
        LOG_ERROR(LogRenderService, "帧录制失败(帧 {}): {}", Packet.FrameNumber, E.what());
        // GPU 时间戳状态回滚: 列表被 reset 后已录制的复制/复位/写入全部
        // 作废, 查询池与读回缓冲内容维持本帧录制前状态 —— 恢复帧初快照;
        // 异常帧后测量值不再可信 → 降级 nullopt。
        if (Impl->TimestampsSupported && Impl->TimestampPool) {
            TimestampSlotState& TS = Impl->TimestampSlots[TimestampSlotIndex];
            TS.BufferPending = TimestampHadBuffer;
            TS.PoolPending = TimestampHadPool;
            Impl->HasGpuFrameTime.store(false, std::memory_order_release);
        }
        // 保持"槽位必提交"不变量: 复位为空列表后照常提交。
        CommandList->reset();
        // 本帧 UI 纹理/白图上传已随列表作废: 回滚"已上传"状态, 下帧重传。
        Impl->Backend->ui().onFrameRecordingReset();
        // 评审修复: 阴影白图上传同样作废 → 重新挂起(SceneRenderGraph 侧)。
        Impl->Graph->onFrameRecordingReset();

        // ---- 评审修复(2026-12-24): 异常恢复列表重录, 消除"提交即永久停滞" ----
        // 根因链(三文件):
        //   ① 本处 reset() 后列表处于 Initial 状态, 直接 submitFrame 会把
        //      未执行列表交给 RhiThread;
        //   ② VulkanQueue::submit 校验 Executable(VulkanSync.cpp:272-274)
        //      对 Initial 列表抛 logic_error;
        //   ③ RhiSystem.cpp:212-214 吞掉该异常 → 槽位 fence 永不置位、
        //      present 等待的 renderFinished 信号量永不置位(呈现永久阻塞)、
        //      交换链图像停留在 Undefined 布局被 present(违 VUID) —— 此后
        //      该槽位每帧 waitSlotCommitted/fence 5s 超时, 渲染永久卡死。
        // 修复: reset 后重录一条最小合法命令列表(begin → 图像 Undefined→
        // Present 屏障 → end)。列表 reset 后未执行任何内容, 图像自 acquire
        // 起恒为 Undefined, 故 Before=Undefined 正确。
        try {
            CommandList->begin();
            rhi::ImageBarrier RecoveryBarrier;
            RecoveryBarrier.Image = Swapchain->getImage(Slot->ImageIndex);
            RecoveryBarrier.Before = rhi::EResourceState::Undefined;
            RecoveryBarrier.After = rhi::EResourceState::Present;
            std::array<rhi::ImageBarrier, 1> const RecoveryBarriers{RecoveryBarrier};
            CommandList->imageBarriers(RecoveryBarriers);
            CommandList->end();
        } catch (std::exception const& RecoveryError) {
            LOG_ERROR(LogRenderService, "异常恢复列表录制失败: {}", RecoveryError.what());
            // 兜底: 再试一次 begin/end 空列表; 若仍失败, 列表状态无法保证
            // Executable —— 提交侧校验异常被 RhiSystem 吞掉, 该槽位不可挽回
            // (渲染降级), 只能依赖引擎层设备重建。
            try {
                CommandList->begin();
                CommandList->end();
            } catch (...) {
                LOG_ERROR(LogRenderService, "槽位恢复彻底失败, 渲染将降级(槽位不可挽回)");
            }
        }
    }

    System.submitFrame(*Slot);
    return EFrameStatus::Rendered;
}

// ============================================================================
// W4 公开门面: 投递 / 状态 / 线程生命周期(游戏线程调用)
// ============================================================================

bool RenderService::startRenderThread()
{
    if (!Impl->Backend) {
        LOG_ERROR(LogRenderService, "startRenderThread 失败: 渲染服务未初始化");
        return false;
    }
    if (!Impl->Thread) {
        Impl->Thread = std::make_unique<RenderThread>(*this);
    }
    return Impl->Thread->start();
}

void RenderService::stopRenderThread() noexcept
{
    // 哨兵帧 → join(幂等); 之后渲染线程不再触碰 RhiSystem / 设备侧缓存。
    if (Impl->Thread) {
        Impl->Thread->stop();
    }
}

bool RenderService::submitFrame(scene::SceneSubmission Submission,
                                ui::UISubmission Ui,
                                uint64_t FrameNumber,
                                float TimeSeconds,
                                float DeltaSeconds)
{
    if (!Impl->Thread || !Impl->Thread->isRunning()) {
        return false;   // 渲染线程未运行(关闭中/未启动): 拒绝投递
    }
    FramePacket Packet;
    Packet.Submission = std::move(Submission);      // 重负载: move 进包(一次所有权转移)
    Packet.Ui = std::move(Ui);                      // 游戏线程构建的拷贝, 渲染线程独占消费
    Packet.SettingsSnapshot = Impl->Settings;       // 设置快照(setSettings 后的新值随本包传递)
    Packet.FrameNumber = FrameNumber;
    Packet.HasUI = !Packet.Ui.DrawLists.empty();
    Packet.TimeSeconds = TimeSeconds;               // 帧时钟通道(W6-1)
    Packet.DeltaSeconds = DeltaSeconds;
    return Impl->Thread->submitFrame(std::move(Packet));
}

bool RenderService::hasFrameCapacity() const noexcept
{
    if (!Impl->Thread || !Impl->Thread->isRunning()) {
        return false;
    }
    return Impl->Thread->hasCapacity();
}

uint64_t RenderService::consumedFrames() const noexcept
{
    if (!Impl->Thread) {
        return 0;
    }
    return Impl->Thread->consumedFrames();
}

EFrameStatus RenderService::lastFrameStatus() const noexcept
{
    // 渲染线程写入, 游戏线程可读(原子); 线程未启动时为 Skipped。
    return Impl->Thread ? Impl->Thread->lastFrameStatus() : EFrameStatus::Skipped;
}

void RenderService::enqueueResize(uint32_t Width, uint32_t Height)
{
    // 游戏线程投递; 渲染线程帧首消费并调 RhiSystem::onResize(多次投递合并)。
    if (Impl->Thread) {
        Impl->Thread->enqueueResize(Width, Height);
    }
}

void RenderService::setSettings(RenderSettings InSettings)
{
    // 游戏线程: bump 推进版本号, 更新门面副本; 新快照随下一帧包传递, 渲染
    // 线程帧首与已应用版本比对后 Graph->setSettings(版本失效重编路径,
    // 见 recordFrame)。Graph 仅渲染线程持有, 此处不再直调。
    InSettings.bump();            // 推进版本号(帧图计划缓存按此失效)
    Impl->Settings = InSettings;
}

void RenderService::setUILogicalSize(uint32_t Width, uint32_t Height) noexcept
{
    // 游戏线程每帧可调; 只更新设置副本的 UI 逻辑尺寸字段, 不推进版本号
    // (逻辑尺寸不参与帧图计划缓存键, 版本不动即不触发重编)。新值随下一帧
    // 包快照传递, recordFrame 据此换算 FrameView.LogicalWidth/Height(P1-1)。
    Impl->Settings.UILogicalWidth = Width;
    Impl->Settings.UILogicalHeight = Height;
}

void RenderService::setUIDpiScale(float DpiScale) noexcept
{
    // 游戏线程每帧可调; 同上不推进版本号。≤0 视为未设置(recordFrame 回落 1.0)。
    Impl->Settings.UIDpiScale = DpiScale;
}

RenderSettings const& RenderService::settings() const noexcept
{
    return Impl->Settings;
}

void RenderService::invalidateDeviceResources() noexcept
{
    // 设备失效(P1-4 恢复路径): 前提是渲染线程已 join, 无并发录制。帧图管线
    // 缓存与后端全部 GPU 侧缓存(着色器模块/材质绑定/网格/UI 纹理几何)清空,
    // 帧图计划缓存与时间戳池一并复位; 资产 CPU 副本保留(重建后可重新上传)。
    // 评审修复(2026-12-24): 前置条件校验 —— 渲染线程必须已 stop(引擎侧
    // RenderModule::onPreShutdown 已先 stopRenderThread, 契约见其注释);
    // 运行中调用会与 recordFrame 并发清空设备侧缓存(数据竞争/崩溃)。
    assert(!Impl->Thread || !Impl->Thread->isRunning());
    if (Impl->Thread && Impl->Thread->isRunning()) {
        LOG_ERROR(LogRenderService,
                  "invalidateDeviceResources: 渲染线程仍在运行(前置条件违背), 放弃清理");
        return;
    }
    if (Impl->Graph) {
        Impl->Graph->invalidateDeviceResources();
    }
    if (Impl->Backend) {
        Impl->Backend->invalidateDeviceResources();
    }
    // 评审修复: 执行器瞬态堆/材质化缓存/状态机绑定旧设备对象, 设备重建后
    // 必须一并清理(此前漏清 → 新设备上复用旧资源)。
    if (Impl->Executor) {
        Impl->Executor->invalidate();
    }
    Impl->GraphCache.clear();
    Impl->TimestampPool.reset();
    Impl->TimestampSlots.clear();
    Impl->TimestampsSupported = false;
    Impl->HasGpuFrameTime.store(false, std::memory_order_release);
}

RenderBackend& RenderService::backend() noexcept
{
    assert(Impl->Backend != nullptr && "RenderService: initialize 之前访问 backend()");
    return *Impl->Backend;
}

std::optional<double> RenderService::lastGpuFrameTimeNs() const noexcept
{
    // 尚无任何已读回数据(首轮前)/ 时间戳路径不可用 / 异常降级时为 nullopt
    // (copyQueryResults 异步读回, 见文件头注释)。评审修复(2026-12-24):
    // 标志+值原子对 —— acquire 读标志后读值, 消除原 optional<double>
    // 跨线程读写的形式化 UB(遥测值允许陈旧, 但不得是 UB)。
    if (!Impl->HasGpuFrameTime.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    return Impl->LastGpuFrameTimeNs.load(std::memory_order_acquire);
}

} // namespace pictor::mirfak
