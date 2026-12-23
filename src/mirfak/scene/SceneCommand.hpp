#pragma once
// ============================================================================
// SceneCommand.hpp — Scene 增量提交命令流(W2)与渲染线程实例表示
// ============================================================================
//
// 依据: 渲染线程数据表示与通道设计报告 §4.1 / 渲染管线实现任务书 W2。
// 本头是游戏线程 → 渲染线程的"帧状态通道"契约:
//   * SceneCommand   —— 128B 对齐命令(对应 ENQUEUE_RENDER_COMMAND), 经
//                       infra::MPMCQueue 提交, 渲染线程帧首 drainCommands 消费;
//   * RSceneInstance —— 槽位实例表元素(对应 FPrimitiveSceneInfo), 冷字段 AoS;
//   * TransformPage  —— 热变换 SoA 分页 + 双缓冲([0] Front 读 / [1] Back 写,
//                       帧尾整页换向); 槽位由 (TransformPage, TransformSlot) 寻址;
//   * SceneInstanceRef —— 世代句柄(Index = 槽位, Epoch = 世代), 与
//                       infra::HandlePool 同约定: Epoch 从 1 起步, 0 保留无效。
//
// 线程契约: 所有结构体平凡可拷贝、值语义, 可安全跨线程; 命令载荷内唯一
// 的指针是 Create 的握手回填单元格(见 CreatePayload::RefOut 注释)。
//
// 布局契约: TransformPage 与 CullResult(见 Culling.hpp)字段按报告 §4.1
// 原样命名排布, M2/M4 直接消费, 不要改动。

#include <infra/functions/Handle.hpp>
#include <infra/math/Geometry.hpp>
#include <infra/math/Matrix.hpp>
#include <mirfak/material/Material.hpp>
#include <mirfak/scene/Scene.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace pictor::mirfak::scene {

// ============================================================================
// 句柄与枚举
// ============================================================================

struct SceneInstanceTag {};
using SceneInstanceRef = infra::Handle<SceneInstanceTag>;

/** @brief 实例标志位(报告 §4.1 位定义, 不要挪位)。 */
enum class EInstanceFlags : uint32_t
{
    None          = 0,
    CastShadow    = 1u << 0,
    ReceiveShadow = 1u << 1,
    Visible       = 1u << 2,
    Static        = 1u << 3,
    Selected      = 1u << 4,
};

/** @brief 实例类别(渲染线程按 Kind 分流: Light 入 VisibleLights, 其余入 VisibleSlots)。 */
enum class EInstanceKind : uint8_t
{
    StaticMesh, SkinnedMesh, Decal, Probe, Light, Particles, Volume,
};

// 报告 §4.1 写作 MaterialHandle; 材质层既有类型为 MaterialInstanceHandle,
// 此处按报告命名做等价别名(同一 infra::Handle 世代语义, 不新增句柄体系)。
using MaterialHandle = material::MaterialInstanceHandle;

[[nodiscard]] constexpr bool hasFlag(EInstanceFlags Value, EInstanceFlags Flag) noexcept
{
    return (static_cast<uint32_t>(Value) & static_cast<uint32_t>(Flag)) != 0;
}

[[nodiscard]] constexpr EInstanceFlags operator|(EInstanceFlags Left, EInstanceFlags Right) noexcept
{
    return static_cast<EInstanceFlags>(static_cast<uint32_t>(Left) | static_cast<uint32_t>(Right));
}

[[nodiscard]] constexpr EInstanceFlags operator&(EInstanceFlags Left, EInstanceFlags Right) noexcept
{
    return static_cast<EInstanceFlags>(static_cast<uint32_t>(Left) & static_cast<uint32_t>(Right));
}

[[nodiscard]] constexpr EInstanceFlags operator~(EInstanceFlags Value) noexcept
{
    return static_cast<EInstanceFlags>(~static_cast<uint32_t>(Value));
}

constexpr EInstanceFlags& operator|=(EInstanceFlags& Left, EInstanceFlags Right) noexcept
{
    Left = Left | Right;
    return Left;
}

constexpr EInstanceFlags& operator&=(EInstanceFlags& Left, EInstanceFlags Right) noexcept
{
    Left = Left & Right;
    return Left;
}

// ============================================================================
// RSceneInstance — 槽位实例表元素(冷字段 AoS)
// ============================================================================

struct RSceneInstance
{
    uint32_t Epoch{0};                     // 世代: 1 起步, 0 保留无效(销毁时 +1)
    EInstanceFlags Flags{EInstanceFlags::None};
    EInstanceKind Kind{EInstanceKind::StaticMesh};
    uint8_t VisibilityMask{0xFF};          // 相机掩码(全 0 = 不可见; M2 帧视图掩码求交落地前仅支持该语义)
    uint16_t RenderGroup{0};
    uint8_t LodCount{1};
    MeshHandle Mesh{};
    std::array<MaterialHandle, 8> Materials{};
    uint8_t MaterialCount{0};
    infra::AABB LocalBounds{};             // 冷: 仅创建/换网格时写
    uint32_t TransformPage{0};
    uint32_t TransformSlot{0};
    uint32_t BvhLeaf{0};                   // 所在 BVH 的叶节点索引(空闲槽 = ~0u)
};

static_assert(sizeof(RSceneInstance) == 128, "槽位实例表元素布局按报告 §4.1 固定");

// ============================================================================
// TransformPage — 热变换 SoA 分页 + 双缓冲
// ============================================================================

struct TransformPage
{
    static constexpr uint32_t PageSize = 256;                 // 2 的幂: 槽位 = 页内低 8 位
    std::array<infra::Mat4f, PageSize> LocalToWorld[2];       // [0] = Front 读, [1] = Back 写
    std::array<infra::Mat4f, PageSize> PrevLocalToWorld[2];   // 上一帧变换(运动向量)
};

static_assert((TransformPage::PageSize & (TransformPage::PageSize - 1)) == 0,
              "页大小必须为 2 的幂(位运算寻址)");
static_assert(sizeof(TransformPage) == 4 * 256 * 64, "双缓冲 SoA 页布局按报告 §4.1 固定");

// ============================================================================
// 命令载荷(按 Op 解释; 全部平凡可拷贝; 首字段统一为 Epoch 校验世代)
// ============================================================================

/** @brief Create: 建实例 + 回填句柄握手(一次写入, 游戏线程轮询)。 */
struct CreatePayload
{
    EInstanceFlags Flags{EInstanceFlags::None};
    EInstanceKind Kind{EInstanceKind::StaticMesh};
    uint8_t VisibilityMask{0xFF};
    uint16_t RenderGroup{0};
    MeshHandle Mesh{};
    infra::Mat4f LocalToWorld{infra::Mat4f::identity()};
    uint8_t MaterialCount{0};
    uint8_t _pad[7]{};
    // 握手回填单元格: 渲染线程 drain 时把 {槽位, 世代} 写入; 游戏线程轮询至有效。
    // 该指针是命令流中唯一的跨线程指针 —— 属控制原语(一次 store, 不读回), 非场景
    // 数据指针; 契约: 代理在握手回填(或其 Destroy 被消费)前不得析构/移动。
    std::atomic<SceneInstanceRef>* RefOut{nullptr};
};
static_assert(sizeof(CreatePayload) == 96, "Create 载荷恰好占满 96B 载荷区");
static_assert(std::is_trivially_copyable_v<CreatePayload>);

/** @brief Destroy: 世代递增 + 槽位归还空闲链(旧句柄即刻失效)。 */
struct DestroyPayload
{
    uint32_t Epoch{0};
};
static_assert(offsetof(DestroyPayload, Epoch) == 0);

/** @brief UpdateTransform: 仅变换(LocalToWorld); Static 实例收到即协议违例。 */
struct UpdateTransformPayload
{
    uint32_t Epoch{0};
    uint8_t _pad[12]{};
    infra::Mat4f LocalToWorld{infra::Mat4f::identity()};
};
static_assert(offsetof(UpdateTransformPayload, Epoch) == 0);
static_assert(sizeof(UpdateTransformPayload) <= 96);
static_assert(std::is_trivially_copyable_v<UpdateTransformPayload>);

/** @brief UpdateBounds: 本地包围盒(创建/换网格时补齐; 触发 BVH 叶更新)。 */
struct UpdateBoundsPayload
{
    uint32_t Epoch{0};
    infra::AABB LocalBounds{};
};
static_assert(offsetof(UpdateBoundsPayload, Epoch) == 0);
static_assert(sizeof(UpdateBoundsPayload) <= 96);
static_assert(std::is_trivially_copyable_v<UpdateBoundsPayload>);

/** @brief SetVisibility: 相机掩码 + 主可见开关。 */
struct SetVisibilityPayload
{
    uint32_t Epoch{0};
    // 与 RSceneInstance::VisibilityMask 同宽(评审修复 M3: 原 uint32_t 与
    // 槽位 uint8_t 不一致, RenderScene 侧曾以 &0xFF 静默截断)。相机掩码
    // 求交(M2 帧视图接入)落地前仅支持"全 0 = 不可见"语义。
    uint8_t VisibilityMask{0xFF};
    uint8_t Visible{1};
    uint8_t _pad[2]{};
};
static_assert(offsetof(SetVisibilityPayload, Epoch) == 0);
static_assert(sizeof(SetVisibilityPayload) <= 96);
static_assert(std::is_trivially_copyable_v<SetVisibilityPayload>);

/** @brief SetAssets: 网格 + 材质数组(包围盒走 UpdateBounds 单独命令)。 */
struct SetAssetsPayload
{
    uint32_t Epoch{0};
    MeshHandle Mesh{};
    uint8_t MaterialCount{0};
    uint8_t _pad[3]{};
    std::array<MaterialHandle, 8> Materials{};
};
static_assert(offsetof(SetAssetsPayload, Epoch) == 0);
static_assert(sizeof(SetAssetsPayload) <= 96);
static_assert(std::is_trivially_copyable_v<SetAssetsPayload>);

/** @brief UpdateParticles: GPU 粒子模拟参数(M4 落地; 当前校验后暂存语义留白)。 */
struct UpdateParticlesPayload
{
    uint32_t Epoch{0};
    float Time{0.0f};
    float DeltaTime{0.0f};
    uint8_t Emitting{0};
    uint8_t _pad[3]{};
};
static_assert(offsetof(UpdateParticlesPayload, Epoch) == 0);
static_assert(sizeof(UpdateParticlesPayload) <= 96);
static_assert(std::is_trivially_copyable_v<UpdateParticlesPayload>);

// ============================================================================
// SceneCommand — 128B 对齐命令(对应 ENQUEUE_RENDER_COMMAND)
// ============================================================================

struct alignas(128) SceneCommand
{
    enum class EOp : uint8_t
    {
        Create, UpdateTransform, UpdateBounds,
        SetVisibility, SetAssets, UpdateParticles, Destroy,
    };

    EOp Op{EOp::Create};
    uint8_t _pad[7]{};
    uint32_t Slot{0};                          // 目标槽位(Create 时由 drain 分配后写入实例)
    // 载荷区字节数: 命名常量(评审 2026-12-22 §4: 非静态成员 Payload 不能出现在
    // 模板成员函数的 constexpr 上下文中, clang 22 起拒绝 static_assert(sizeof(T) <= Payload.size())).
    static constexpr size_t PayloadSize = 96;
    // 断言仅表达"PayloadSize 可被 max_align 整除"(便于按对齐块估算)。注意它
    // 不表示载荷区实际地址 max_align 对齐: Payload 的偏移为 12B(Op 1 + _pad 7
    // + Slot 4)。访问一律经 as<T>()/store<T>() 的 memcpy, 不依赖对齐, 因此
    // 无实际问题 —— 原注释"载荷区保持 max_align 对齐"与事实不符, 已修正。
    static_assert(PayloadSize % alignof(std::max_align_t) == 0, "载荷区字节数须为 max_align 的整数倍");
    std::array<std::byte, PayloadSize> Payload{};   // 按 Op 解释, 经 as<T>()/store<T>() 访问

    /**
     * @brief 载荷读出(平凡可拷贝 + 尺寸约束的编译期校验)。
     * @tparam T 载荷结构体; 必须平凡可拷贝且 sizeof(T) <= 96
     * @return 载荷值副本(值语义跨线程安全)
     */
    template <typename T>
    [[nodiscard]] T as() const noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>,
                      "SceneCommand::as<T>: 载荷类型必须平凡可拷贝(跨线程值语义)");
        static_assert(sizeof(T) <= PayloadSize,
                      "SceneCommand::as<T>: 载荷类型超过 96B 载荷区");
        T Result;
        std::memcpy(&Result, Payload.data(), sizeof(T));
        return Result;
    }

    /**
     * @brief 载荷写入(同样约束; 生产侧使用)。
     * @tparam T 载荷结构体; 必须平凡可拷贝且 sizeof(T) <= 96
     */
    template <typename T>
    void store(T const& Value) noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>,
                      "SceneCommand::store<T>: 载荷类型必须平凡可拷贝(跨线程值语义)");
        static_assert(sizeof(T) <= PayloadSize,
                      "SceneCommand::store<T>: 载荷类型超过 96B 载荷区");
        std::memcpy(Payload.data(), &Value, sizeof(T));
    }

    /** @brief 工厂: 组包一条命令(测试/代理共用)。 */
    template <typename T>
    [[nodiscard]] static SceneCommand make(EOp Operation, uint32_t TargetSlot, T const& PayloadValue) noexcept
    {
        SceneCommand Command;
        Command.Op = Operation;
        Command.Slot = TargetSlot;
        Command.store(PayloadValue);
        return Command;
    }
};

static_assert(sizeof(SceneCommand) == 128, "SceneCommand 固定 128B(缓存行对齐, 报告 §4.1)");
static_assert(alignof(SceneCommand) == 128);
static_assert(std::is_nothrow_move_constructible_v<SceneCommand>
              && std::is_nothrow_move_assignable_v<SceneCommand>,
              "SceneCommand 必须满足 MPMCQueue 的 nothrow 移动契约");

/** @brief 命令载荷统一世代读取(约定: 实例定向命令载荷首 4 字节恒为 Epoch)。 */
[[nodiscard]] inline uint32_t commandEpoch(SceneCommand const& Command) noexcept
{
    uint32_t Epoch = 0;
    std::memcpy(&Epoch, Command.Payload.data(), sizeof(Epoch));
    return Epoch;
}

} // namespace pictor::mirfak::scene
