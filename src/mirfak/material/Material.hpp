#pragma once
// ============================================================================
// Material.hpp — 材质系统: 模板 / 实例 / 参数打包
// ============================================================================
//
// 四层结构(设计提案第 4 节):
//   Shader + ShaderManifest   —— 着色器与参数模式(见 shaders/)
//   MaterialTemplate          —— 模板: 着色器 + 域 + 参数默认值
//   MaterialInstance          —— 实例: 只存与默认不同的参数, 脏标记驱动重打包
//   MaterialBinder            —— 运行时绑定: UBO 打包 + RBindGroup(见下)
//
// P1 范围: uniform 标量/向量/矩阵参数(set0 UBO 打包; Mat4 具值槽语义,
// 列主序 16 分量按 std140 写入); 材质级纹理槽 —— 清单声明的
// Texture2D/TextureCube 参数, 实例持有 shared_ptr<RTexture>, Binder 写入
// set0 组合图像采样器条目。独立采样器/存储缓冲槽与多 set 材质绑定为后续
// 里程碑。
//
// W5 线程归属(报告 §5.2 方案 A, 与方案 B 快照双缓冲不混用): 逻辑线程只写
// 待定队列。MaterialInstance 持有可选 PendingMaterialParams(装配期按库级
// 开关创建); setFloat/setVec4/setMat4/setTexture 在通道启用时仅入队, 渲染
// 线程帧首 applyPending 排空落地并标 Dirty/TexturesDirty; 通道未启用
// (单线程离线路径)时直接落地 —— 既有同步调用语义不变。

#include <infra/containers/MPMCQueue.hpp>   // PendingMaterialParams(待定命令队列)
#include <infra/math/Matrix.hpp>   // Mat4f(setMat4 行主序重载)
#include <infra/rhi/Rhi.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>
#include <mirfak/shaders/ShaderManifest.hpp>

namespace pictor::mirfak::material {

enum class EMaterialDomain : uint8_t
{
    Surface,     // BasePass 参与光照
    PostProcess, // 后处理链
    UI,          // UI Pass
    Particle,    // 粒子 Pass
    Volume,      // 体积雾等
    Debug,       // 调试绘制
};

struct MaterialTemplateTag {};
struct MaterialInstanceTag {};
using MaterialTemplateHandle = infra::Handle<MaterialTemplateTag>;
using MaterialInstanceHandle = infra::Handle<MaterialInstanceTag>;

/** @brief 模板参数默认值(值槽按打包尺寸上限 64B; 纹理槽仅绑定类纹理参数)。 */
struct ParamDefault
{
    std::string Name;
    shaders::EParamType Type{shaders::EParamType::Float};
    // 值槽: 仅值类参数使用; 有效字节 = packedSizeOf(Type)(≤64B = 16 float),
    // 标量取 [0], Mat4 为列主序 16 分量(与 render::SceneShaderLayout 约定一致)。
    std::array<float, 16> Value{};
    // 纹理槽: 仅 Texture2D/TextureCube 参数使用; 未提供默认(nullptr)时
    // MaterialBinder 跳过该绑定点写入(当前 HLSL 未采样, 安全)。
    std::shared_ptr<rhi::RTexture> Texture;
};

static_assert(sizeof(std::array<float, 16>) == 64, "值槽固定 64 字节(打包尺寸上限)");

struct MaterialTemplateDesc
{
    std::string Name;
    std::string Shader;                    // 内建着色器名(如 "scene_unlit")
    EMaterialDomain Domain{EMaterialDomain::Surface};
    std::vector<ParamDefault> Params;
};

/** @brief 模板运行时数据(渲染线程访问; 池内存储)。 */
struct MaterialTemplate
{
    MaterialTemplateDesc Desc;
    shaders::ShaderManifest const* Manifest{nullptr};
    // 打包后 uniform 段字节数 = max(清单偏移 + packedSizeOf)(值类参数; C4)。
    uint32_t UniformSize{0};
    // 与 Desc.Params 对齐的打包偏移: 直接采用清单 ManifestParam::Offset
    // (SPIR-V Offset 装饰真值), 声明序不影响布局; 未通过校验/绑定类参数记
    // 哨兵 ~0u。
    std::vector<uint32_t> ParamOffset;
};

// ============================================================================
// 待定参数通道(报告 §5.2 方案 A: 逻辑线程只写待定队列, 渲染线程帧首落地)
// ============================================================================

/** @brief 待定参数命令类别(applyPending 落地路径按类别分流)。 */
enum class EPendingParamKind : uint32_t
{
    Float,       // 值槽前导 1 分量(标量写 x)
    Vec4,        // 值槽前导 4 分量(xyzw)
    Mat4,        // 值槽全 16 分量(列主序 64B)
    Texture,     // 纹理槽(shared_ptr 载荷, 整槽替换)
    TextureName, // 纹理名(装配期惰性绑定: 渲染线程 bind 时经注册表解析)
};

/**
 * @brief 一条待定参数命令: 平凡值载荷(参数索引 + 类别 + 64B 值槽) +
 *        纹理 shared_ptr / 纹理名。
 * 布局: 平凡部分(索引/类别/值槽)满足值语义跨线程拷贝; 纹理指针/纹理名
 * 为非平凡载荷, 仅随 MPMCQueue 槽位认领以移动语义转移所有权(见
 * PendingMaterialParams 线程契约), 不存在跨线程并发读写同一 shared_ptr
 * 或 string 的场景。
 */
struct PendingParamCommand
{
    uint32_t ParamIndex{0};                         // 与 Desc.Params/Values/Textures 对齐
    EPendingParamKind Kind{EPendingParamKind::Float};
    std::array<float, 16> Value{};                  // 值槽 64B(仅值类命令使用)
    std::shared_ptr<rhi::RTexture> Texture;         // 纹理载荷(仅 Texture 命令使用)
    std::string Name;                               // 纹理名载荷(仅 TextureName 命令使用)
};

static_assert(std::is_nothrow_move_constructible_v<PendingParamCommand>
              && std::is_nothrow_move_assignable_v<PendingParamCommand>,
              "PendingParamCommand 必须满足 MPMCQueue 的 nothrow 移动契约");

/**
 * @brief 每实例一个的待定参数命令队列(有界无锁 MPMC, 容量 64 = 2 的幂)。
 *
 * 线程契约: 生产端 = 游戏/逻辑线程(setFloat/setVec4/setMat4/setTexture),
 * 消费端 = 渲染线程(MaterialLibrary::applyPending 帧首排空)。队列是两端
 * 唯一共享点, 无需外锁: MPMCQueue 槽位序号协议(acquire/release)保证发布
 * 与认领互斥, 单元格一经认领即归消费者独占 —— 无撕裂读。
 * 队满策略: 丢新命令(tryEnqueue 返回 false), 参数保持上一落地值 —— 不
 * 降级为直写值槽, 否则会引入游戏线程对值槽的并发写竞态。
 */
struct PendingMaterialParams
{
    static constexpr uint32_t Capacity = 64;   // 单帧参数命令预算(2 的幂, MPMCQueue 要求)
    infra::MPMCQueue<PendingParamCommand, Capacity> Commands;

    /** @brief 入队(游戏/逻辑线程); 队满返回 false(该命令被丢弃)。 */
    [[nodiscard]] bool tryEnqueue(PendingParamCommand& Command) noexcept
    {
        return Commands.tryPush(Command);
    }

    /** @brief 出队(渲染线程); 队空返回 nullopt。 */
    [[nodiscard]] std::optional<PendingParamCommand> tryDequeue() noexcept
    {
        return Commands.tryPop();
    }
};

/**
 * @brief 实例运行时数据。
 *
 * 线程归属(报告 §5.2 方案 A):
 *   * Values/Textures/Dirty/TexturesDirty/Version —— 仅渲染线程写: 装配期
 *     (createInstance)单线程写默认值, 稳态由 applyPending 落地与
 *     MaterialBinder 消费; 游戏线程不写这些字段。
 *   * Pending —— 跨线程唯一共享点: 装配期按库级开关一次性创建, 之后指针
 *     不可变(两线程只读); 游戏/逻辑线程经 set* 入队, 渲染线程经
 *     applyPending 排空(nullptr = 通道未启用, set* 直接落地)。
 *   * UniformBuffer/BindGroup/BindGeneration —— 仅渲染线程(MaterialBinder)。
 */
struct MaterialInstance
{
    MaterialTemplateHandle Template;
    // 值槽: 与 Desc.Params 对齐; 有效字节 = packedSizeOf(Type), Mat4 列主序。
    std::vector<std::array<float, 16>> Values;
    // 纹理槽: 与 Desc.Params 对齐; 仅 Texture2D/TextureCube 参数有效。
    std::vector<std::shared_ptr<rhi::RTexture>> Textures;
    // 纹理名槽(惰性绑定): 与 Textures 对齐; 非空 = 该槽位的贴图按注册表名
    // 解析(MaterialBinder::bind 在渲染线程首次绑定时落地到 Textures)——
    // 装配期无需等待纹理创建完成(纹理创建在渲染线程帧首 drain 落地)。
    std::vector<std::string> TextureNames;
    bool Dirty{true};                    // 值槽变化 → 重写 UBO
    bool TexturesDirty{false};           // 纹理槽变化 → 重建绑定组
    uint64_t Version{0};

    // 待定参数命令队列(nullptr = 同步落地路径; 见结构注释的线程归属)。
    std::unique_ptr<PendingMaterialParams> Pending;

    // GPU 侧缓存(仅渲染线程, MaterialBinder 填充)
    std::shared_ptr<rhi::RBuffer> UniformBuffer;
    std::shared_ptr<rhi::RBindGroup> BindGroup;
    uint64_t BindGeneration{0};     // 与 MaterialBinder 世代对齐(设备失效检测)
};

class MaterialLibrary
{
public:
    /** @brief 创建模板: 按清单校验参数并计算打包布局。 */
    [[nodiscard]] MaterialTemplateHandle createTemplate(MaterialTemplateDesc const& Desc);

    /** @brief 由模板创建实例(参数取默认值)。 */
    [[nodiscard]] MaterialInstanceHandle createInstance(MaterialTemplateHandle Template);

    [[nodiscard]] MaterialTemplate* get(MaterialTemplateHandle TemplateHandle) noexcept;
    [[nodiscard]] MaterialTemplate const* get(MaterialTemplateHandle TemplateHandle) const noexcept;
    [[nodiscard]] MaterialInstance* get(MaterialInstanceHandle InstanceHandle) noexcept;
    [[nodiscard]] MaterialInstance const* get(MaterialInstanceHandle InstanceHandle) const noexcept;

    // ---- 实例参数写入(按名字 → 模板参数表解析; 成功返回 true) ----
    // 线程契约(报告 §5.2 方案 A): 本组接口由游戏/逻辑线程调用。
    //   待定通道启用(enablePendingChannel)后创建的实例: 写入仅入队, 渲染
    //   线程帧首 applyPending 落地标 Dirty; 队满时返回 false 且该命令被丢弃
    //   (参数保持上一落地值)。
    //   待定通道未启用(单线程离线路径): 直接落地, 行为与 v1 同步语义一致。
    /**
     * @brief 浮点参数写入(非矩阵值类参数写值槽 x 分量; 标量/向量均接受,
     *        矩阵返回 false —— 单独写分量无矩阵语义, M4 清单类型校验)。
     * @param InstanceHandle 实例句柄; 失效返回 false
     * @param Name 参数名(按模板参数表解析); 不存在/绑定类/矩阵参数返回 false
     * @param Value 写入值
     * @return 通道启用 = 已入队(队满 false); 未启用 = 已落地
     */
    bool setFloat(MaterialInstanceHandle InstanceHandle, std::string_view Name, float Value);

    /**
     * @brief 向量参数写入(仅 Vec2/Vec3/Vec4 参数; 写值槽前 4 分量, 其余分量
     *        保持原值; 标量/矩阵返回 false —— M4 清单类型校验)。
     * @param InstanceHandle 实例句柄; 失效返回 false
     * @param Name 参数名; 不存在/绑定类/标量/矩阵参数返回 false
     * @param Value xyzw 四分量
     * @return 通道启用 = 已入队(队满 false); 未启用 = 已落地
     */
    bool setVec4(MaterialInstanceHandle InstanceHandle, std::string_view Name, std::array<float, 4> const& Value);

    /**
     * @brief Mat4 值槽写入(仅 Mat4 参数; 列主序 16 分量, 与 SceneShaderLayout
     *        约定一致, std140 4 列 × 16B 直接拷贝; 类型不符返回 false —— M4)。
     * @return 通道启用 = 已入队(队满 false); 未启用 = 已落地
     */
    bool setMat4(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                 std::array<float, 16> const& Value);

    /** @brief Mat4 值槽写入(行主序 infra::Mat4f 输入, 内部转置为列主序)。 */
    bool setMat4(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                 infra::Mat4f const& Value);

    /**
     * @brief 材质级纹理槽写入(仅 Texture2D/TextureCube 参数; 传 nullptr 清空槽位)。
     * @return 通道启用 = 已入队(队满 false); 未启用 = 已落地
     */
    bool setTexture(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                    std::shared_ptr<rhi::RTexture> Texture);

    /**
     * @brief 材质级纹理槽按注册表名写入(仅 Texture2D/TextureCube 参数; 装配期
     *        惰性绑定)。纹理注册(TextureRegistry::registerTexture)与材质装配
     *        解耦: 名字在渲染线程 MaterialBinder::bind 首次绑定时经注册表解析
     *        (纹理创建在渲染线程帧首 drain 落地), 装配线程无需等待纹理就绪。
     * @param Name      参数名(按模板参数表解析)
     * @param TextureName 注册表键(TextureRegistry::registerTexture 的 Name)
     * @return 通道启用 = 已入队(队满 false); 未启用 = 已落地
     */
    bool setTextureName(MaterialInstanceHandle InstanceHandle, std::string_view Name,
                        std::string TextureName);

    /**
     * @brief 材质级纹理槽读取(读取已落地值; 待定通道下须在 applyPending 之后
     *        或由渲染线程读取 —— 与 setTexture 并发时返回值为未定义)。
     * 非纹理参数/未设置/句柄失效返回 nullptr。
     */
    [[nodiscard]] std::shared_ptr<rhi::RTexture> getTexture(MaterialInstanceHandle InstanceHandle,
                                                            std::string_view Name) const;

    /**
     * @brief 启用待定参数通道(报告 §5.2 方案 A)。
     * @note 线程契约: 仅装配线程在 createInstance 之前调用一次; 置位后创建的
     *       实例携带待定队列(set* 变为仅入队), 置位前创建的实例无队列、
     *       保持同步落地。开关置位后跨线程只读, 不得再写。
     */
    void enablePendingChannel() noexcept;

    /**
     * @brief 帧首落地(渲染线程): 排空全部实例的待定队列, 按入队序应用到
     *        值槽/纹理槽并置 Dirty/TexturesDirty。
     * @return 本帧落地的命令总数(无待定通道/空队列时为 0)
     * @note 无队列实例跳过(其 set* 走同步路径, 无积压)。同一实例同一参数的
     *       多条命令按序应用、末条生效; 落地与游戏线程入队并发安全(MPMCQueue),
     *       本函数只写渲染线程拥有的槽位(见 MaterialInstance 线程归属)。
     */
    size_t applyPending() noexcept;

    /** @brief 清空全部模板/实例(设备失效路径; GPU 缓存见 MaterialBinder)。 */
    void clear() noexcept;

    [[nodiscard]] size_t templateCount() const noexcept { return Templates.size(); }
    [[nodiscard]] size_t instanceCount() const noexcept { return Instances.size(); }

private:
    [[nodiscard]] uint32_t paramIndex(MaterialInstanceHandle InstanceHandle, std::string_view Name) const;

    infra::HandlePool<MaterialTemplateTag, MaterialTemplate> Templates;
    infra::HandlePool<MaterialInstanceTag, MaterialInstance> Instances;

    // 待定参数通道开关: 装配期单线程写(enablePendingChannel), 之后跨线程
    // 只读; createInstance 按它决定是否创建实例待定队列。
    bool PendingChannelEnabled{false};
};

/** @brief 按类型打包大小与对齐(供值槽有效字节/测试契约; 偏移布局见
 *         MaterialTemplate::ParamOffset —— 已改为清单反射真值, C4)。 */
[[nodiscard]] uint32_t packedSizeOf(shaders::EParamType Type) noexcept;
[[nodiscard]] uint32_t packedAlignOf(shaders::EParamType Type) noexcept;

} // namespace pictor::mirfak::material
