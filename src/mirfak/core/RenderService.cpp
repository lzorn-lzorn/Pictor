// RenderService.cpp — 渲染服务门面(实时路径)实现
// ============================================================================
//
// renderFrame 帧流程(录制线程顺序执行):
//   1. RhiSystem 未初始化 → Skipped; 设备状态 != Ready → DeviceLost(预检,
//      在 beginFrame 之前);
//   2. System.beginFrame() 取得槽位 {Index, ImageIndex, Generation}(槽位
//      fence 等待 + acquire 由 RhiSystem/提交线程完成); 无槽位 → Skipped
//      (交换链过期, 引擎层走 onResize 重建);
//   3. 取槽位命令列表与交换链; UploadManager 按槽位重置游标;
//   4. SceneSubmission 复制一份 move 进 RenderScene 投影;
//   5. 构图: RDG + FrameView(backbuffer 导入由 SceneRenderGraph::build 内部
//      完成 —— 见该文件头注释, 本服务不再 createTexture); Graph.build →
//      compile(RdgCache) → Executor.execute;
//   6. 呈现屏障 ColorAttachment → Present; CommandList.end; releaseTransient;
//      异常路径 CommandList.reset() 保持"槽位必提交"不变量;
//   7. System.submitFrame(Slot)(列表所有权随槽位流转, 本函数不持留 CommandList);
//
// 时间戳(v1 简化): 可选 RQueryPool(Count = 2 × MaxFramesInFlight, 每槽位
// 帧首/帧尾各写一次)。槽位 fence 退休保证上一轮同槽位结果已就绪, 下一轮
// 录制前 tryGetResults(Wait=false), 失败保持旧值; 槽位首轮跳过读回(查询
// 未初始化, 直接 getResults 违反 VUID-vkGetQueryPoolResults-None-09401),
// 只复位并写入。设备不支持(池创建失败 / TimestampValidBits=0)时
// lastGpuFrameTimeNs 恒 nullopt。性能里程碑将升级为 copyQueryResults
// 到缓冲的异步读回。
//
// 注意 submitFrame 语义: 列表所有权随槽位流转, 录制完即提交; 不要持留 CommandList
// 引用 —— 本实现所有命令列表使用均在 submitFrame 之前完成。

#include <mirfak/core/RenderService.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/UploadManager.hpp>
#include <mirfak/render/SceneRenderGraph.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/ui/UI.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <array>
#include <cassert>
#include <exception>
#include <memory>
#include <utility>

namespace pictor::mirfak {

DECLARE_LOG_CATEGORY(LogRenderService, "#8E44AD");

struct RenderService::Impl
{
    RenderSettings                        Settings;
    std::unique_ptr<RenderBackend>        Backend;
    scene::RenderScene                    Scene;
    rdg::RdgCache                         GraphCache;
    std::unique_ptr<render::SceneRenderGraph> Graph;
    std::unique_ptr<rdg::RdgExecutor>        Executor;   // 持久化: 瞬态堆跨帧复用

    // ---- 时间戳查询(可选路径) ----
    std::shared_ptr<rhi::RQueryPool> TimestampPool;
    bool                             TimestampsSupported{false};
    double                           TimestampPeriodNs{0.0};   // 每 tick 纳秒数
    std::optional<double>            LastGpuFrameTimeNs;
    // 位 i: 槽位 i 已录制过至少一轮时间戳 —— 首轮 getResults 会读到
    // 未初始化的查询(VUID-vkGetQueryPoolResults-None-09401), 须跳过.
    uint64_t                         TimestampInitializedMask{0};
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

        // 设备侧缓存集(上传/着色器/材质/网格/UI)。
        Impl->Backend = std::make_unique<RenderBackend>(System.device(), InSettings.MaxFramesInFlight);

        // 时间戳查询池(可选): 每槽位 2 个(帧首/帧尾), 共 2 × MaxFramesInFlight。
        rhi::QueryPoolDescriptor QueryDesc;
        QueryDesc.Type = rhi::EQueryType::Timestamp;
        QueryDesc.Count = std::max(2u, InSettings.MaxFramesInFlight * 2);
        QueryDesc.DebugName = "frame_timestamps";
        Impl->TimestampPool = System.device().createQueryPool(QueryDesc);

        rhi::DeviceLimits const& Limits = System.device().getLimits();
        if (Impl->TimestampPool && Limits.TimestampValidBits > 0 && Limits.TimestampPeriodNanoseconds > 0.0) {
            Impl->TimestampsSupported = true;
            Impl->TimestampPeriodNs = Limits.TimestampPeriodNanoseconds;
        } else {
            Impl->TimestampPool.reset();   // 视为不支持
        }

        Impl->Graph = std::make_unique<render::SceneRenderGraph>(*Impl->Backend);
        Impl->Executor = std::make_unique<rdg::RdgExecutor>(Impl->Backend->device());
        Impl->Graph->setSettings(Impl->Settings);
        return true;
    } catch (std::exception const& E) {
        LOG_ERROR(LogRenderService, "initialize 失败: {}", E.what());
        Impl->Graph.reset();
        Impl->Executor.reset();          // 瞬态堆释放先于设备侧缓存
        std::fprintf(stderr, "[probe] RenderService::shutdown executor reset done\n");
        Impl->Backend.reset();
        Impl->TimestampPool.reset();
        return false;
    }
}

void RenderService::shutdown() noexcept
{
    // 逆序释放: Graph 持 Backend 指针, 须先于 Backend; 执行器瞬态堆须在
    // 设备销毁(RhiSystem::shutdown)前释放, 否则 64MB 堆滞留到进程退出,
    // 触发 vkDestroyDevice 泄漏校验与加载器析构断言。
    Impl->Graph.reset();
    Impl->Executor.reset();
    Impl->Backend.reset();
    Impl->TimestampPool.reset();
    Impl->GraphCache.clear();
    Impl->LastGpuFrameTimeNs.reset();
}

bool RenderService::isInitialized() const noexcept
{
    return Impl->Backend != nullptr && rhi::RhiSystem::self().isInitialized();
}

EFrameStatus RenderService::renderFrame(scene::SceneSubmission const& Submission,
                                        ui::UISubmission const* UiSubmission,
                                        uint64_t FrameIndex)
{
    auto& System = rhi::RhiSystem::self();
    if (!System.isInitialized() || !Impl->Backend || !Impl->Graph || !Impl->Executor) {
        return EFrameStatus::Skipped;
    }

    // 设备状态预检(在 beginFrame 之前查一次)。
    if (System.device().getStatus() != rhi::EDeviceStatus::Ready) {
        return EFrameStatus::DeviceLost;
    }

    // 槽位: fence 等待 + acquire(失败即交换链过期, 引擎层重建后重试)。
    std::optional<rhi::RhiSystem::FrameSlot> const Slot = System.beginFrame();
    if (!Slot) {
        return EFrameStatus::Skipped;
    }

    std::shared_ptr<rhi::RCommandList> CommandList = System.commandList(Slot->Index);
    std::shared_ptr<rhi::RSwapchain> const Swapchain = System.swapchain();
    if (!CommandList || !Swapchain) {
        return EFrameStatus::Skipped;
    }

    // 上传槽位: 内部槽位数 = Settings.MaxFramesInFlight(与 RhiSystem 对齐),
    // 再取模防御两者不一致。
    Impl->Backend->uploads().beginFrame(Slot->Index % Impl->Backend->uploads().frameSlots());

    // 场景投影: 复制后 move 消费(渲染线程可安全持有)。
    scene::SceneSubmission Copy = Submission;
    Impl->Scene.apply(std::move(Copy));

    try {
        rdg::RDG G("frame");

        // 帧视图: backbuffer 导入由 SceneRenderGraph::build 内部完成,
        // 本服务只提供交换链图像与视图(约定见 SceneRenderGraph.cpp)。
        render::FrameView View;
        View.Width = System.swapchainWidth();
        View.Height = System.swapchainHeight();
        // UI 逻辑尺寸(逻辑点): 未设置时回退 DPI=1(逻辑 = 像素).
        View.LogicalWidth = Impl->Settings.UiLogicalWidth > 0 ? Impl->Settings.UiLogicalWidth : View.Width;
        View.LogicalHeight = Impl->Settings.UiLogicalHeight > 0 ? Impl->Settings.UiLogicalHeight : View.Height;
        View.BackbufferFormat = Swapchain->getFormat();
        View.BackbufferImage = Swapchain->getImage(Slot->ImageIndex);
        View.BackbufferView = Swapchain->getImageView(Slot->ImageIndex);
        View.ClearBackbuffer = true;
        View.ClearColor = rhi::ClearColorValue{0.02f, 0.02f, 0.03f, 1.0f};
        View.FrameSlot = Slot->Index;
        View.FrameIndex = static_cast<uint32_t>(FrameIndex);

        // UI: v1 仅取第一张绘制列表(多列表/多窗口为后续里程碑)。
        ui::UIDrawList const* UiList = nullptr;
        bool ReuseUiBuffers = false;
        if (UiSubmission != nullptr && !UiSubmission->DrawLists.empty()) {
            UiList = &UiSubmission->DrawLists.front();
            ReuseUiBuffers = !UiList->Changed;   // 保留模式: 未变更则复用 GPU 缓冲
        }

        // 调试绘制: 场景数据的一部分(Game 提供), 空列表时调试 pass 自动跳过
        Impl->Graph->build(G, View, Impl->Scene, &Impl->Scene.debugLines(), UiList, ReuseUiBuffers);

        rdg::RdgPlan Plan = G.compile(Impl->GraphCache);
        rdg::ExecContext Ctx;

        CommandList->begin();

        // ---- 时间戳(可选; v1 简化路径) ----
        uint32_t const QueryBase = Slot->Index * 2;   // 每槽位帧首/帧尾两个索引
        if (Impl->TimestampsSupported && Impl->TimestampPool) {
            // 槽位首轮跳过读回(查询从未写入, getResults 违反 Vulkan 校验),
            // 只复位并写入; 之后每轮经 fence 保证上一轮同槽位结果已就绪.
            if (Impl->TimestampInitializedMask & (uint64_t{1} << Slot->Index)) {
                // 同槽位上一轮(经 fence 保证已完成的帧)的结果异步读取。
                std::array<uint64_t, 2> Values{};
                if (Impl->TimestampPool->getResults(QueryBase, 2, Values, false)) {
                    double const Elapsed = static_cast<double>(Values[1] - Values[0]) * Impl->TimestampPeriodNs;
                    Impl->LastGpuFrameTimeNs = Elapsed;
                }
            }
            CommandList->resetQueries(Impl->TimestampPool, QueryBase, 2);
            CommandList->writeTimestamp(Impl->TimestampPool, QueryBase);   // 帧首
            Impl->TimestampInitializedMask |= (uint64_t{1} << Slot->Index);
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
        Impl->Executor->releaseTransient();
    } catch (std::exception const& E) {
        LOG_ERROR(LogRenderService, "帧录制失败(帧 {}): {}", FrameIndex, E.what());
        // 保持"槽位必提交"不变量: 复位为空列表后照常提交。
        CommandList->reset();
    }

    System.submitFrame(*Slot);
    return EFrameStatus::Rendered;
}

void RenderService::setUiLogicalSize(uint32_t Width, uint32_t Height) noexcept {
    if (Impl->Settings.UiLogicalWidth == Width && Impl->Settings.UiLogicalHeight == Height) {
        return;
    }
    Impl->Settings.UiLogicalWidth = Width;
    Impl->Settings.UiLogicalHeight = Height;
}

void RenderService::setSettings(RenderSettings InSettings)
{
    InSettings.bump();            // 推进版本号(帧图计划缓存按此失效)
    Impl->Settings = InSettings;
    if (Impl->Graph) {
        Impl->Graph->setSettings(Impl->Settings);
    }
}

RenderSettings const& RenderService::settings() const noexcept
{
    return Impl->Settings;
}

RenderBackend& RenderService::backend() noexcept
{
    assert(Impl->Backend != nullptr && "RenderService: initialize 之前访问 backend()");
    return *Impl->Backend;
}

std::optional<double> RenderService::lastGpuFrameTimeNs() const noexcept
{
    // 时间戳池不可用(或结果尚未可取)时为 nullopt(v1 简化, 见文件头注释)。
    return Impl->LastGpuFrameTimeNs;
}

} // namespace pictor::mirfak
