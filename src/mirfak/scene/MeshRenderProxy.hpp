#pragma once
// ============================================================================
// MeshRenderProxy.hpp — 游戏线程侧场景实例代理(W2)
// ============================================================================
//
// 对应 FPrimitiveSceneProxy: 逻辑对象在游戏线程的唯一渲染代言人。
// 线程契约(任务书 0.3.2):
//   * 游戏线程只碰 MeshRenderProxy / 命令队列; 渲染线程独占 RenderScene 全部;
//   * 代理只与命令队列交互 —— 构造函数注入 RenderScene 的 MPMCQueue 引用;
//   * 全部通信为 SceneCommand 值拷贝 + 一次 Create 握手回填(原子单元格,
//     见 SceneCommand.hpp 的 CreatePayload::RefOut 契约)。
//
// 生命周期:
//   create() 入队一条 Create(含初始变换); 渲染线程 drain 时分配槽位并把
//   {槽位, 世代} 回填句柄单元格。回填前的一切状态变更(材质/包围盒/可见性/
//   变换)在代理内缓冲, 句柄有效后由 flushPending() 一次性补齐入队 ——
//   因此约定: 游戏循环每帧调用一次 flushPending()(或任一变更方法自动前置
//   flush, 幂等)。destroy() 置销毁标记: 句柄有效立即入队 Destroy, 否则待
//   flush 时补发。
//
// 注意: 代理不可拷贝/移动 —— 握手单元格地址在 Create 命令里被引用, 移动会
// 令其悬垂(契约见 CreatePayload::RefOut)。析构同理: 在途 Create 未完成握手
// 回填前不得销毁 RefCell, 故析构函数会等待握手完成(见实现注释), 契约要求
// 命令队列与渲染线程在代理析构期间保持存活。

#include <infra/containers/MPMCQueue.hpp>
#include <infra/math/Transform.hpp>

#include <atomic>
#include <array>
#include <span>

#include <mirfak/scene/SceneCommand.hpp>

namespace pictor::mirfak::scene {

class MeshRenderProxy
{
public:
    /**
     * @brief 构造: 注入命令队列(游戏线程经此向渲染线程提交)。
     * @param Queue 必须与 RenderScene::commands() 同一实例; 引用存活期 >= 代理存活期
     */
    explicit MeshRenderProxy(infra::MPMCQueue<SceneCommand>& Queue) noexcept
        : Queue(&Queue)
    {
    }

    MeshRenderProxy(MeshRenderProxy const&) = delete;
    MeshRenderProxy& operator=(MeshRenderProxy const&) = delete;
    MeshRenderProxy(MeshRenderProxy&&) = delete;
    MeshRenderProxy& operator=(MeshRenderProxy&&) = delete;

    /**
     * @brief 析构: 等待在途 Create 的握手回填完成后才销毁 RefCell(见实现)。
     * @note 语义: 1) 存活代理自动补发 Destroy 清理渲染侧槽位; 2) Create 未
     *       入队则直接析构(队列无引用 &RefCell 的命令); 3) 否则轮询握手
     *       单元格至有效(2 秒兜底超时告警)。契约: 队列与渲染线程在析构
     *       期间必须存活(见类头注释)。
     */
    ~MeshRenderProxy();

    /**
     * @brief 创建实例(仅一次; 重复调用或销毁后调用为 no-op): 入队 Create 命令。
     * @param Kind 实例类别(Light 入剔除结果的 VisibleLights)
     * @param Flags 标志位(Visible 控制剔除参与; Static 入静态 BVH 且禁变换命令)
     * @param Mesh 网格句柄
     * @param LocalBounds 本地包围盒(句柄回填后经 UpdateBounds 命令补齐)
     * @param LocalToWorld 初始变换(随 Create 载荷立即生效)
     * @param Materials 材质数组(句柄回填后经 SetAssets 命令补齐)
     * @param VisibilityMask 相机掩码(全 0 = 不可见)
     * @param RenderGroup 渲染分组(剔除排序高位键)
     */
    void create(EInstanceKind Kind, EInstanceFlags Flags, MeshHandle Mesh,
                infra::AABB const& LocalBounds, infra::Transform const& LocalToWorld,
                std::span<MaterialHandle const> Materials = {},
                uint8_t VisibilityMask = 0xFF, uint16_t RenderGroup = 0);

    /**
     * @brief 更新变换: 仅在相对上次成功入队值实际变化时入队 UpdateTransform。
     * @note 握手未完成时先缓冲(flushPending 补发); 销毁后为 no-op。
     */
    void update(infra::Transform const& NewLocalToWorld);

    /** @brief 更新本地包围盒(创建/换网格后调用)。 */
    void updateBounds(infra::AABB const& LocalBounds);

    /** @brief 更换网格与材质数组(至多 8 个)。 */
    void setAssets(MeshHandle Mesh, std::span<MaterialHandle const> Materials);

    /** @brief 可见性: 相机掩码 + 主开关(入队 SetVisibility)。 */
    void setVisibility(uint8_t VisibilityMask, bool Visible);

    /** @brief 销毁: 入队 Destroy(世代推进, 旧句柄与旧命令即刻失效)。 */
    void destroy();

    /**
     * @brief 补齐 Create 之后的缓冲状态(幂等; 每帧或随任一变更方法自动调用)。
     * @note 渲染线程 drain 过 Create 后, 本方法补发 UpdateBounds/SetAssets/
     *       SetVisibility/UpdateTransform/Destroy(按此顺序)。
     */
    void flushPending();

    /** @brief 当前句柄(握手完成前为无效值; 销毁后保持旧值, 见 isRefValid)。 */
    [[nodiscard]] SceneInstanceRef ref() const noexcept { return RefCell.load(std::memory_order_acquire); }

    /** @brief 句柄是否有效(握手已完成且未销毁)。 */
    [[nodiscard]] bool isRefValid() const noexcept
    {
        return !Destroyed && ref().isValid();
    }

private:
    /** @brief 入队失败(队列满)时置脏, 由 flushPending 重试。 */
    [[nodiscard]] bool push(SceneCommand const& Command);

    infra::MPMCQueue<SceneCommand>* Queue{nullptr};
    std::atomic<SceneInstanceRef> RefCell{SceneInstanceRef{}}; // 渲染线程一次 store 回填
    infra::Transform LastLocalToWorld{};                       // 上次成功入队的变换(变化检测)

    // ---- 缓冲状态(握手前累积; 各自脏标记驱动 flush 补发) ----
    CreatePayload PendingCreate{};   // Create 载荷快照(入队失败时 flush 重试)
    bool Created{false};
    bool CreateSent{false};
    bool PendingBounds{false};
    bool PendingAssets{false};
    bool PendingVisibility{false};
    bool PendingTransform{false};
    bool Destroyed{false};
    bool DestroySent{false};
    infra::AABB PendingLocalBounds{};
    MeshHandle PendingMesh{};
    std::array<MaterialHandle, 8> PendingMaterials{};
    uint8_t PendingMaterialCount{0};
    uint8_t PendingVisibilityMask{0xFF};   // 相机掩码(与 RSceneInstance/载荷同宽 uint8_t, 见 M3)
    bool PendingVisible{true};
};

} // namespace pictor::mirfak::scene
