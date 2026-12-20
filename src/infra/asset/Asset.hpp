#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// Asset.hpp — 全引擎统一资产容器(infra/asset 模块)
// ============================================================================
//
// [定位]
//   Asset 是"二进制信封": 场景/对象/光源/图片/字体/UI 描述…任何资产先封装
//   成同一种 Asset, 再进入加载、缓存、序列化、传输管线。它不做语义解析:
//   负载字节由类别对应的 IAssetCodec 解释(见 AssetCodec.hpp)。
//
// [二进制封装(PAS1, 小端)]
//   +0  u32 Magic        'PAS1' = 0x31534150
//   +4  u16 Version      当前 1
//   +6  u16 Flags        EAssetFlags
//   +8  u32 Type         EAssetType 原始值
//   +12 u32 HeaderCrc    crc32(字节 [0..11] ∪ [16..63], 自身字段清零参与)
//   +16 u64 PayloadSize  封装体内负载字节数(压缩后)
//   +24 u64 RawSize      解压后负载字节数
//   +32 u64 PayloadHash  解压后负载的 FNV-1a64(完整性 + 内容去重)
//   +40 GId Id           持久身份(16B; 全零 = 未内嵌, 加载时补发)
//   +56 u32 DepCount     依赖数量
//   +60 u32 Reserved     对齐保留
//   头部定长 64B; 其后依次是:
//     依赖表: DepCount × (u16 ByteLen + UTF-8 文本) —— 每个依赖的 Canonical Url
//     负载  : PayloadSize 字节(可能已压缩; v1 恒不压缩)
//   注意: 自身 Url 不入封装(来源由加载上下文提供), 身份只认 Id; 依赖入封装。
//
// [状态机]
//   Empty --注入字节--> Loaded --解码--> Ready
//     \                                   /
//      \--------- 任意阶段失败 --> Failed(Error 记录原因, 可重试)
//   拷贝/比较/序列化只依赖元数据与字节, 与状态无关; Ready 缓存的原生对象
//   不参与 pack 输出。
//
// [线程契约]
//   值语义: 内部 std::shared_ptr<Impl>, 拷贝 O(1) 共享同一负载。解码
//   (as<T>() 的首次填充)与字节注入(finishLoad)由 AssetManager 串行化;
//   Ready 后只读, 任意线程可并发读。Asset 自身不持有锁。
//
// [与既有设施的分工]
//   Url       : 来源与运行时注册表键(相等/哈希见 Url.hpp); Asset 不重复路径逻辑
//   GId       : 跨会话持久身份(引用、序列化); Url.hash 只作进程内键
//   Handle    : 运行时槽位句柄(AssetManager 内部), 不持久化
//   Any       : Ready 后原生对象缓存(infra/containers/Any.hpp)
//   ImageFile : Texture 类别解码器的实现, 复用 loadFromMemory 自识别格式
//   FontFile  : Font 类别解码器的实现(本模块内置, 见 FontFile.hpp)

#include <infra/asset/AssetType.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/containers/Any.hpp>
#include <infra/functions/GId.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace infra::asset {

class PICTOR_CORE_API Asset {
private:
    /** @brief 共享实现: 元数据 + 负载字节 + 解码缓存。 */
    struct Impl {
        infra::url::Url SourceUrl;
        EAssetType Type{EAssetType::Unknown};
        GId Id;                               // 全零 = 未分配, finishLoad 时补发
        std::vector<std::byte> Bytes;         // 负载(解压后)
        std::vector<infra::url::Url> Dependencies;
        uint64_t PayloadHash{0};
        EAssetState State{EAssetState::Empty};
        std::string Error;
        mutable infra::Any Decoded;           // Ready 后缓存原生对象
    };

public:
    // ---- 构造 ----
    Asset();   // 定义于 Asset.cpp(NSDMI 的 make_shared 需 Impl 完整)
    /**
     * @brief 由 Url 构造"待加载壳"(Empty 态): 元数据齐, 字节由 AssetManager
     *        经 Provider 注入(finishLoad)。类型缺省时按扩展名推断。
     */
    explicit Asset(infra::url::Url InUrl, EAssetType InType = EAssetType::Unknown);

    /** @brief 与构造等价(显式工厂), 便于链式调用。 */
    [[nodiscard]] static Asset fromUrl(infra::url::Url InUrl, EAssetType InType = EAssetType::Unknown);

    /** @brief 已持有字节时直接构造(Loaded 态, 立即计算哈希、补发 Id)。 */
    [[nodiscard]] static Asset fromBytes(infra::url::Url InUrl, EAssetType InType,
                                         std::span<std::byte const> Bytes);

    /** @brief 从 PAS1 二进制封装解包; Origin 注入来源 Url(封装内不含)。 */
    [[nodiscard]] static std::expected<Asset, std::string>
    unpack(std::span<std::byte const> Blob, infra::url::Url Origin = {}) noexcept;

    /** @brief 按 Url 扩展名推断类别(失败返回 Unknown; 大小写不敏感)。 */
    [[nodiscard]] static EAssetType inferTypeFromUrl(infra::url::Url const& InUrl) noexcept;

    // ---- 元数据 ----
    [[nodiscard]] infra::url::Url const& url() const noexcept { return Impl_->SourceUrl; }
    [[nodiscard]] EAssetType type() const noexcept { return Impl_->Type; }
    [[nodiscard]] EAssetState state() const noexcept { return Impl_->State; }
    [[nodiscard]] GId id() const noexcept { return Impl_->Id; }
    [[nodiscard]] std::string const& error() const noexcept { return Impl_->Error; }

    // ---- 数据 ----
    /** @brief 负载字节(解压后; Empty/Failed 为空)。 */
    [[nodiscard]] std::span<std::byte const> bytes() const noexcept { return Impl_->Bytes; }
    /** @brief 负载解压后大小。 */
    [[nodiscard]] size_t size() const noexcept { return Impl_->Bytes.size(); }
    /** @brief 负载 FNV-1a64(内容指纹)。 */
    [[nodiscard]] uint64_t payloadHash() const noexcept { return Impl_->PayloadHash; }
    /** @brief 依赖列表(Canonical Url)。 */
    [[nodiscard]] std::span<infra::url::Url const> dependencies() const noexcept { return Impl_->Dependencies; }

    // ---- 解码 ----
    /**
     * @brief 取解码后的原生对象。首次调用触发 IAssetCodec::decode 并缓存
     *        (Loaded→Ready); 类别无注册解码器或解码失败返回 nullptr,
     *        原因见 error()(状态落 Failed)。
     */
    template <typename T>
    [[nodiscard]] T const* as() const
    {
        auto& Impl = *Impl_;   // shared_ptr 指向物可经 const Asset 修改(语义: 填充缓存)
        if (Impl.State == EAssetState::Ready) {
            return Impl.Decoded.castPtr<T>();
        }
        if (Impl.State != EAssetState::Loaded) {
            return nullptr;    // Empty/Failed 直接拒绝
        }
        if (!decodeCached()) { // 非模板辅助: 状态迁移 + 缓存填充(Asset.cpp)
            return nullptr;
        }
        return Impl.Decoded.castPtr<T>();
    }

    // ---- 生命周期(由 AssetManager 驱动) ----
    /** @brief 注入负载字节: Empty→Loaded, 计算/校验哈希, 记录依赖。 */
    std::expected<void, std::string> finishLoad(std::vector<std::byte> Bytes,
                                                std::vector<infra::url::Url> Dependencies = {});
    /**
     * @brief 追加依赖(仅 Loaded/Ready 态; Empty/Failed 拒绝)。
     * @note 供管线步骤提取跨资产引用(如 UI 描述内的字体路径)后写入依赖表,
     *       pack 与数据库记录自动携带。
     */
    std::expected<void, std::string> addDependency(infra::url::Url Dependency);
    /** @brief 置为失败(记录诊断信息, 允许后续重试)。 */
    void fail(std::string Reason);

    // ---- 封装 ----
    /** @brief 打包为 PAS1 二进制(元数据 + 依赖表 + 负载; 含 Id/哈希)。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> pack() const;

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return state() != EAssetState::Failed;
    }

private:
    /** @brief Loaded → Ready 的状态迁移与解码缓存; 失败落 Failed 返回 false。 */
    [[nodiscard]] bool decodeCached() const;

    std::shared_ptr<Impl> Impl_ = std::make_shared<Impl>();
};

} // namespace infra::asset
