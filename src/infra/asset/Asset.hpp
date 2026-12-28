#pragma once

// ============================================================================
// Asset.hpp — 全引擎统一资产容器(infra/asset 模块)
// ============================================================================
//
// [定位]
//   Asset 是"二进制信封": 场景/对象/光源/图片/字体/数据表…任何资产先封装
//   成同一种 Asset, 再进入加载、缓存、序列化、传输管线。它不做语义解析:
//   负载字节由类别对应的 IAssetCodec 解释(见 AssetCodec.hpp)。
//
// [二进制封装(PAS2, 小端)]
//   +0  u32 Magic        'PAS2' = 0x32534150
//   +4  u16 Version      当前 1
//   +6  u16 Flags        未识别位显式拒绝; v1 恒 0(压缩位保留)
//   +8  u32 Type         EAssetType 原始值
//   +12 u32 HeaderCrc    crc32(字节 [0..11] ∪ [16..95], 自身字段清零参与)
//   +16 u64 PayloadSize  负载节字节数
//   +24 u64 RawSize      v1 = PayloadSize(压缩引入后为解压大小)
//   +32 u8×32 ContentId  BLAKE3-256(内容身份 + 完整性校验)
//   +64 GId Id           持久身份(16B; 全零 = 未内嵌, 加载时补发)
//   +80 u32 DepCount     依赖数量
//   +84 u32 SectionCount 节数量(v1 = 1)
//   +88 u64 SectionTableOffset
//   头部定长 96B; 其后依次是:
//     依赖表: DepCount × { u16 Role + u16 UrlLen + Url 字节 + u64 ContentHash }
//     节表  : SectionCount × 32B { u32 KindId, u64 Offset, u64 Size,
//              u64 RawSize, u8 Flags, 7B 保留 }
//     节体  : 主负载节 KindId = 0xFFFF0001(MainPayload)
//   注意: 自身 Url 不入封装(来源由加载上下文提供), 身份只认 Id; 依赖入封装。
//
// [状态机]
//   Empty --注入字节--> Loaded --解码--> Ready
//     \                                   /
//      \--------- 任意阶段失败 --> Failed(Error 记录原因, 可重试)
//   拷贝/比较/序列化只依赖元数据与字节, 与状态无关; Ready 缓存的原生对象
//   不参与 pack 输出。
//
// [运行期编辑(mutate/fromNative/unload)]
//   游戏内手工创建与修改资产走 codec 编码路径: fromNative(原生对象 → 负载
//   字节)与 mutate(解码 → 修改 → 重编码 → 重算内容身份)。不经过导入管线、
//   不触碰构建缓存 —— 与构建期 ImportService 是两个明确的域。
//
// [线程契约]
//   值语义: 内部 std::shared_ptr<Core>, 拷贝 O(1) 共享同一负载。解码
//   (as<T>() 的首次填充)与字节注入(finishLoad)由 AssetManager 串行化;
//   Ready 后只读, 任意线程可并发读。Asset 自身不持有锁。

#include <infra/common/Export.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/AssetType.hpp>
#include <infra/asset/DependencyRole.hpp>
#include <infra/asset/hash/ContentId.hpp>
#include <infra/common/Url.hpp>
#include <infra/containers/Any.hpp>
#include <infra/functions/GId.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace infra::asset{
class PICTOR_CORE_API Asset {
private:
    /** @brief 共享实现: 元数据 + 负载字节 + 解码缓存。 */
    struct Core {
        EAssetType                   Type{EAssetType::Unknown};
        ContentId                    PayloadContentId{}; // BLAKE3-256(内容身份 + 完整性)
        infra::Url                   SourceUrl;
        GId                          Id;    // 全零 = 未分配, finishLoad 时补发
        std::vector<std::byte>       Bytes; // 负载(解压后)
        std::vector<AssetDependency> Dependencies;
        EAssetState                  State{EAssetState::Empty};
        std::string                  Error;
        mutable infra::Any           Decoded; // Ready 后缓存原生对象
    };

public:
    // ---- 构造 ----
    Asset(); // 定义于 Asset.cpp(NSDMI 的 make_shared 需 Impl 完整)
    /**
     * @brief 由 Url 构造"待加载壳"(Empty 态): 元数据齐, 字节由 AssetManager
     *        经 Provider 注入(finishLoad)。类型缺省时按扩展名推断。
     */
    explicit Asset(infra::Url InUrl, EAssetType InType = EAssetType::Unknown);

    /** @brief 与构造等价(显式工厂), 便于链式调用。 */
    [[nodiscard]] static Asset fromUrl(infra::Url InUrl, EAssetType InType = EAssetType::Unknown);

    /** @brief 已持有字节时直接构造(Loaded 态, 立即计算内容身份、补发 Id)。 */
    [[nodiscard]] static Asset fromBytes(infra::Url                 InUrl,
                                         EAssetType                 InType,
                                         std::span<std::byte const> Bytes);

    /**
     * @brief 由原生对象经 codec 编码构造(Loaded 态)—— 游戏内手工创建资产的
     *        规范入口, 不经过导入管线。
     * @tparam T 原生对象类型(可拷贝; 经 infra::Any 交给 codec)
     * @param InUrl 资产定位符(注册表键; 唯一性由 AssetManager 裁决)
     * @param InType 资产类别(须已注册 codec)
     * @return 编码成功 = Loaded 资产; 无 codec / 编码失败 = 诊断信息
     */
    template<typename T>
    [[nodiscard]] static std::expected<Asset, std::string>
    fromNative(infra::Url InUrl, EAssetType InType, T const &Native) {
        IAssetCodec* Codec = AssetCodecRegistry::instance().find(InType);
        if (!Codec) {
            return std::unexpected("fromNative: no codec registered for asset type '"
                                   + std::string(assetTypeName(InType)) + "'");
        }
        std::expected<std::vector<std::byte>, std::string> Encoded =
            Codec->encode(infra::Any{Native});
        if (!Encoded) {
            return std::unexpected("fromNative: encode failed: " + Encoded.error());
        }
        return fromBytes(std::move(InUrl), InType, *Encoded);
    }

    /** @brief 从 PAS2 二进制封装解包; Origin 注入来源 Url(封装内不含)。 */
    [[nodiscard]] static std::expected<Asset, std::string>
    unpack(std::span<std::byte const> Blob, infra::Url Origin = {}) noexcept;

    /** @brief 按 Url 扩展名推断类别(失败返回 Unknown; 大小写不敏感)。 */
    [[nodiscard]] static EAssetType inferTypeFromUrl(infra::Url const &InUrl) noexcept;

    // ---- 元数据 ----
    [[nodiscard]] infra::Url const &url() const noexcept {
        return ImplPtr->SourceUrl;
    }

    [[nodiscard]] EAssetType type() const noexcept {
        return ImplPtr->Type;
    }

    [[nodiscard]] EAssetState state() const noexcept {
        return ImplPtr->State;
    }

    [[nodiscard]] GId id() const noexcept {
        return ImplPtr->Id;
    }

    [[nodiscard]] std::string const &error() const noexcept {
        return ImplPtr->Error;
    }

    // ---- 数据 ----
    /** @brief 负载字节(解压后; Empty/Failed 为空)。 */
    [[nodiscard]] std::span<std::byte const> bytes() const noexcept {
        return ImplPtr->Bytes;
    }

    /** @brief 负载解压后大小。 */
    [[nodiscard]] size_t size() const noexcept {
        return ImplPtr->Bytes.size();
    }

    /** @brief 负载 BLAKE3-256 内容身份(内容指纹)。 */
    [[nodiscard]] ContentId contentId() const noexcept {
        return ImplPtr->PayloadContentId;
    }

    /** @brief 类型化依赖边列表(带角色与内容指纹)。 */
    [[nodiscard]] std::span<AssetDependency const> dependencies() const noexcept {
        return ImplPtr->Dependencies;
    }

    // ---- 解码 ----
    /**
     * @brief 取解码后的原生对象。首次调用触发 IAssetCodec::decode 并缓存
     *        (Loaded→Ready); 类别无注册解码器或解码失败返回 nullptr,
     *        原因见 error()(状态落 Failed)。
     */
    template<typename T>
    [[nodiscard]] T const *as() const {
        auto &Impl = *ImplPtr; // shared_ptr 指向物可经 const Asset 修改(语义: 填充缓存)
        if (Impl.State == EAssetState::Ready) {
            return Impl.Decoded.castPtr<T>();
        }
        if (Impl.State != EAssetState::Loaded) {
            return nullptr; // Empty/Failed 直接拒绝
        }
        if (!decodeCached()) {
            // 非模板辅助: 状态迁移 + 缓存填充(Asset.cpp)
            return nullptr;
        }
        return Impl.Decoded.castPtr<T>();
    }

    // ---- 生命周期(由 AssetManager 驱动) ----
    /** @brief 标记异步加载在途: Empty→Loading(请求已发出, 字节在途)。 */
    void markLoading();
    /**
     * @brief 注入负载字节: Empty/Loading→Loaded, 计算内容身份(BLAKE3-256), 记录依赖。
     * @param Dependencies 类型化依赖边(可空)
     */
    std::expected<void, std::string> finishLoad(std::vector<std::byte>       Bytes,
                                                std::vector<AssetDependency> Dependencies = {});

    /**
     * @brief 追加类型化依赖(仅 Loaded/Ready 态; Empty/Failed 拒绝; 同
     *       (Url, Role) 幂等)。
     */
    std::expected<void, std::string> addDependency(infra::Url           Dependency,
                                                   EAssetDependencyRole Role =
                                                       EAssetDependencyRole::Generic,
                                                   uint64_t ContentHash = 0);

    /** @brief 移除依赖(仅 Loaded/Ready 态; 无此依赖报错)。 */
    std::expected<void, std::string> removeDependency(infra::Url const &Dependency);

    /** @brief 置为失败(记录诊断信息, 允许后续重试)。 */
    void fail(std::string Reason);

    // ---- 运行期编辑 ----
    /**
     * @brief 就地修改原生对象: 解码 → Fn(T&) → 经 codec 重编码负载 →
     *        重算内容身份。状态保持 Ready, 旧字节被新字节替换。
     * @tparam T 原生对象类型(须与 as<T>() 一致)
     * @tparam Fn 修改回调(T& 参数; 返回类型忽略)
     * @return 失败诊断(状态未变)
     */
    template<typename T, typename Fn>
    std::expected<void, std::string> mutate(Fn &&Mutator) {
        auto &Impl = *ImplPtr;
        if (Impl.State == EAssetState::Empty) {
            return std::unexpected("mutate: asset has no bytes");
        }
        if (Impl.State == EAssetState::Failed) {
            return std::unexpected("mutate: asset failed: " + Impl.Error);
        }
        T const* Current = as<T>();
        if (!Current) {
            return std::unexpected("mutate: decode failed: " + Impl.Error);
        }
        Mutator(*const_cast<T *>(Current)); // 修改缓存的唯一原生对象
        IAssetCodec* Codec = AssetCodecRegistry::instance().find(Impl.Type);
        if (!Codec) {
            return std::unexpected("mutate: no codec registered for asset type '"
                                   + std::string(assetTypeName(Impl.Type)) + "'");
        }
        std::expected<std::vector<std::byte>, std::string> Encoded =
            Codec->encode(Impl.Decoded);
        if (!Encoded) {
            return std::unexpected("mutate: encode failed: " + Encoded.error());
        }
        Impl.Bytes            = std::move(*Encoded);
        Impl.PayloadContentId = ContentId::compute(Impl.Bytes);
        return {};
    }

    /**
     * @brief 深拷贝为新资产(新身份、新 Url、负载与依赖复制, 解码缓存不复制)。
     * @param NewUrl 新定位符(唯一性由 AssetManager 裁决)
     */
    [[nodiscard]] Asset clone(infra::Url NewUrl) const;

    /** @brief 改定位符(仅元数据; 注册表索引由 AssetManager::rename 负责重键)。 */
    void setUrl(infra::Url InUrl) {
        ImplPtr->SourceUrl = std::move(InUrl);
    }

    /** @brief 卸负载: 清字节/依赖/解码缓存, 回 Empty(身份/Url/类型保留)。 */
    void unloadPayload();

    /** @brief 卸解码缓存: Ready→Loaded(负载字节保留, 可再次 as<T>() 解码)。 */
    void unloadDecoded();

    // ---- 封装 ----
    /** @brief 打包为 PAS2 二进制(元数据 + 类型化依赖表 + 节表 + 负载)。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> pack() const;

    [[nodiscard]] explicit operator bool() const noexcept {
        return state() != EAssetState::Failed;
    }

private:
    /** @brief Loaded → Ready 的状态迁移与解码缓存; 失败落 Failed 返回 false。 */
    [[nodiscard]] bool decodeCached() const;

    std::shared_ptr<Core> ImplPtr = std::make_shared<Core>();
};
} // namespace infra::asset
