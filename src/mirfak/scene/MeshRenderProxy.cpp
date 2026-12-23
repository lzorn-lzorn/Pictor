// ============================================================================
// MeshRenderProxy.cpp — 游戏线程侧场景实例代理实现(W2)
// ============================================================================
//
// 命令提交模型:
//   * create()  → 一条 Create(载荷含初始变换 + 握手单元格);
//   * 变更方法   → 缓冲 + flushPending() 尝试立即入队(仅变换/状态实际变化);
//   * flushPending() → 句柄回填后按固定顺序(UpdateBounds → SetAssets →
//                     SetVisibility → UpdateTransform / Destroy)补发缓冲状态,
//                     幂等、可每帧调用;
//   * 入队失败(队列满) → 对应脏标记保留, 下次 flush 重试; 变换按最新值
//     合并(中间值不补发, 语义为"最新状态即可")。
//
// 变化检测: update() 相对 LastLocalToWorld(上次成功入队的值)逐分量精确比较
// (Vec3f/Quaternion 的 operator== 为精确比较, 见 infra/math 约定), 相同值
// 不产生命令 —— 满足"仅实际变化入队"。

#include <mirfak/scene/MeshRenderProxy.hpp>

#include <algorithm>

namespace pictor::mirfak::scene {

// ----------------------------------------------------------------------------

bool MeshRenderProxy::push(SceneCommand const& Command)
{
    // MPMCQueue::tryPush 以非 const 引用接收(成功时移动), 本地副本满足
    // alignas(128) 的按值参数限制(MSVC C2719)。
    SceneCommand Copy = Command;
    return Queue->tryPush(Copy);
}

void MeshRenderProxy::create(EInstanceKind Kind, EInstanceFlags Flags, MeshHandle Mesh,
                             infra::AABB const& LocalBounds, infra::Transform const& LocalToWorld,
                             std::span<MaterialHandle const> Materials,
                             uint8_t VisibilityMask, uint16_t RenderGroup)
{
    if (Created) {
        return; // 每代理仅一次
    }
    Created = true;

    // Create 载荷(初始变换随命令立即生效; RefOut 指向本代理的握手单元格)。
    PendingCreate.Flags = Flags;
    PendingCreate.Kind = Kind;
    PendingCreate.VisibilityMask = VisibilityMask;
    PendingCreate.RenderGroup = RenderGroup;
    PendingCreate.Mesh = Mesh;
    PendingCreate.MaterialCount = 0; // 材质经 SetAssets 补齐(载荷布局预留)
    PendingCreate.LocalToWorld = LocalToWorld.toMatrix();
    PendingCreate.RefOut = &RefCell;

    // 后置状态缓冲(句柄回填后由 flushPending 补齐)。
    PendingLocalBounds = LocalBounds;
    PendingBounds = true;
    if (!Materials.empty()) {
        size_t const Count = (std::min)(Materials.size(), PendingMaterials.size());
        for (size_t Index = 0; Index < Count; ++Index) {
            PendingMaterials[Index] = Materials[Index];
        }
        PendingMaterialCount = static_cast<uint8_t>(Count);
        PendingAssets = true;
    }
    // 评审修复: create 的初始变换是调用时刻的最新值 —— 若 create 前已有
    // 缓冲变换(update 先于 create), 其值是陈旧的, 握手后 flushPending 重放
    // 会把初始变换覆盖回旧值(槽位显示过期变换)。create 吞并该待定变换,
    // 以初始变换为后续变化检测基准。
    PendingTransform = false;
    LastLocalToWorld = LocalToWorld;

    flushPending(); // 立即尝试入队 Create(失败则 CreateSent 保持 false, 由 flush 重试)
}

void MeshRenderProxy::update(infra::Transform const& NewLocalToWorld)
{
    if (Destroyed) {
        return;
    }
    if (NewLocalToWorld.Position == LastLocalToWorld.Position
        && NewLocalToWorld.Rotation == LastLocalToWorld.Rotation
        && NewLocalToWorld.Scale == LastLocalToWorld.Scale
        && !PendingTransform) {
        return; // 无实际变化, 且无未送达的变换
    }
    LastLocalToWorld = NewLocalToWorld;
    PendingTransform = true;
    flushPending();
}

void MeshRenderProxy::updateBounds(infra::AABB const& LocalBounds)
{
    if (Destroyed) {
        return;
    }
    PendingLocalBounds = LocalBounds;
    PendingBounds = true;
    flushPending();
}

void MeshRenderProxy::setAssets(MeshHandle Mesh, std::span<MaterialHandle const> Materials)
{
    if (Destroyed) {
        return;
    }
    PendingMesh = Mesh;
    PendingMaterials.fill(MaterialHandle{});
    size_t const Count = (std::min)(Materials.size(), PendingMaterials.size());
    for (size_t Index = 0; Index < Count; ++Index) {
        PendingMaterials[Index] = Materials[Index];
    }
    PendingMaterialCount = static_cast<uint8_t>(Count);
    PendingAssets = true;
    flushPending();
}

void MeshRenderProxy::setVisibility(uint32_t VisibilityMask, bool Visible)
{
    if (Destroyed) {
        return;
    }
    PendingVisibilityMask = VisibilityMask;
    PendingVisible = Visible;
    PendingVisibility = true;
    flushPending();
}

void MeshRenderProxy::destroy()
{
    if (Destroyed) {
        return;
    }
    Destroyed = true;
    flushPending(); // 句柄有效即入队 Destroy; 否则待握手完成后补发
}

void MeshRenderProxy::flushPending()
{
    if (!Created) {
        return;
    }
    if (!CreateSent) {
        if (!push(SceneCommand::make(SceneCommand::EOp::Create, 0, PendingCreate))) {
            return; // 队列满: 保留 CreateSent = false, 下次重试
        }
        CreateSent = true;
    }

    SceneInstanceRef const Current = ref();
    if (!Current.isValid()) {
        return; // 握手未完成: 状态继续缓冲
    }

    if (Destroyed) {
        if (!DestroySent) {
            if (push(SceneCommand::make(SceneCommand::EOp::Destroy, Current.Index,
                                        DestroyPayload{Current.Epoch}))) {
                DestroySent = true;
            }
        }
        return; // 销毁路径不再补发任何状态
    }

    if (PendingBounds) {
        UpdateBoundsPayload Payload;
        Payload.Epoch = Current.Epoch;
        Payload.LocalBounds = PendingLocalBounds;
        if (push(SceneCommand::make(SceneCommand::EOp::UpdateBounds, Current.Index, Payload))) {
            PendingBounds = false;
        }
    }
    if (PendingAssets) {
        SetAssetsPayload Payload;
        Payload.Epoch = Current.Epoch;
        Payload.Mesh = PendingMesh;
        Payload.MaterialCount = PendingMaterialCount;
        Payload.Materials = PendingMaterials;
        if (push(SceneCommand::make(SceneCommand::EOp::SetAssets, Current.Index, Payload))) {
            PendingAssets = false;
        }
    }
    if (PendingVisibility) {
        SetVisibilityPayload Payload;
        Payload.Epoch = Current.Epoch;
        Payload.VisibilityMask = PendingVisibilityMask;
        Payload.Visible = PendingVisible ? 1 : 0;
        if (push(SceneCommand::make(SceneCommand::EOp::SetVisibility, Current.Index, Payload))) {
            PendingVisibility = false;
        }
    }
    if (PendingTransform) {
        UpdateTransformPayload Payload;
        Payload.Epoch = Current.Epoch;
        Payload.LocalToWorld = LastLocalToWorld.toMatrix();
        if (push(SceneCommand::make(SceneCommand::EOp::UpdateTransform, Current.Index, Payload))) {
            PendingTransform = false;
        }
    }
}

} // namespace pictor::mirfak::scene
