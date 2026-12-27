#pragma once
// ============================================================================
// PkgLayout.hpp — .pkg 运行时包二进制格式定义(infra/asset/pkg 模块)
// ============================================================================
//
// [定位]
//   .pkg 是构建期烘焙、运行期只读的资产打包格式: 把若干已打包为 PAS2 信封的
//   资产集中进一个文件, 以 Url 哈希建立排序索引供 O(log n) 二分查找, 由
//   PakProvider(IAssetProvider 实现)交给 AssetManager 直接加载。
//
// [文件布局(v1, 全字段小端)]
//   文件 = 入口区 | 索引区 | 文件头(20B, 位于文件末尾):
//
//   ┌────────────────────────────────────────────────────┐
//   │ 入口区  EntryCount 段 PAS2 信封, 每段 16B 对齐      │ ← 文件偏移 0 起, 与索引同序
//   │ 索引区  EntryCount × 24B PkgEntry, 按 UrlHash 升序  │ ← 位于 IndexOffset
//   │ 文件头  20B PkgHeader                               │ ← 位于文件末尾
//   └────────────────────────────────────────────────────┘
//
//   文件头 PkgHeader(20B):
//     +0  u32 Magic       'PKG1' = 0x31474B50u(小端)
//     +4  u16 Version     当前 1
//     +6  u16 Flags       保留(v1 必须为 0)
//     +8  u32 EntryCount  索引条目数(≤ 16M)
//     +12 u64 IndexOffset 索引区起点 = 入口区末尾
//
//   索引条目 PkgEntry(24B):
//     +0  u64 UrlHash          infra::Url::hash()(FNV-1a64), 索引排序键
//     +8  u64 ContentFastKey   PAS2 信封头 +32 内嵌 ContentId 的前 8 字节(小端),
//                              即 Asset::contentId().fastKey()
//     +16 u32 Offset           入口字节在文件内的偏移(16B 对齐)
//     +20 u32 Size             入口字节数(原始 PAS2 信封长度)
//
// [注意事项]
//   本头中的 PkgHeader / PkgEntry 仅为字段值容器, 其内存布局不承诺与文件
//   布局一致 —— 全部多字节字段经 impl 小端助手逐字节读写, 严禁按结构体整体
//   memcpy(规避对齐/端序差异)。
//
// [线程契约] 纯数据 / 纯函数; 助手为 constexpr 友好的平凡内联函数。

#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace infra::pkg {

/** @brief 文件魔数: 'PKG1' 小端 = 0x31474B50。 */
inline constexpr uint32_t PkgMagic = 0x31474B50u;
/** @brief 当前格式版本(v1)。 */
inline constexpr uint16_t PkgVersion = 1;
/** @brief v1 支持的标志位取值(必须为 0, 未识别位显式拒绝)。 */
inline constexpr uint16_t PkgFlagsNone = 0;
/** @brief 文件头定长字节数。 */
inline constexpr size_t PkgHeaderSize = 20;
/** @brief 索引条目定长字节数。 */
inline constexpr size_t PkgEntrySize = 24;
/** @brief 入口区每段的字节对齐。 */
inline constexpr size_t PkgEntryAlignment = 16;
/** @brief 缺省最大条目数(16M; buildBundle 的 EntryCountMax 参数可覆盖)。 */
inline constexpr uint32_t PkgDefaultMaxEntryCount = 16u * 1024u * 1024u;

/** @brief 文件头字段容器(字节布局见头注释; 不按结构体整体写入文件)。 */
struct PICTOR_CORE_API PkgHeader {
    uint32_t Magic{0};
    uint16_t Version{0};
    uint16_t Flags{0};
    uint32_t EntryCount{0};
    uint64_t IndexOffset{0};
};

/** @brief 索引条目字段容器(字节布局见头注释; 不按结构体整体写入文件)。 */
struct PICTOR_CORE_API PkgEntry {
    uint64_t UrlHash{0};
    uint64_t ContentFastKey{0};
    uint32_t Offset{0};
    uint32_t Size{0};
};

namespace impl {

// ---- 小端读写(显式逐字节, 规避对齐/端序坑) ----

[[nodiscard]] inline uint16_t readU16Le(std::span<std::byte const> Bytes, size_t Offset) noexcept
{
    return static_cast<uint16_t>(std::to_integer<uint16_t>(Bytes[Offset])
           | (std::to_integer<uint16_t>(Bytes[Offset + 1]) << 8));
}

[[nodiscard]] inline uint32_t readU32Le(std::span<std::byte const> Bytes, size_t Offset) noexcept
{
    return std::to_integer<uint32_t>(Bytes[Offset])
         | (std::to_integer<uint32_t>(Bytes[Offset + 1]) << 8)
         | (std::to_integer<uint32_t>(Bytes[Offset + 2]) << 16)
         | (std::to_integer<uint32_t>(Bytes[Offset + 3]) << 24);
}

[[nodiscard]] inline uint64_t readU64Le(std::span<std::byte const> Bytes, size_t Offset) noexcept
{
    return static_cast<uint64_t>(readU32Le(Bytes, Offset))
         | (static_cast<uint64_t>(readU32Le(Bytes, Offset + 4)) << 32);
}

inline void writeU16Le(std::byte* Target, uint16_t Value) noexcept
{
    Target[0] = static_cast<std::byte>(Value & 0xFFu);
    Target[1] = static_cast<std::byte>(Value >> 8);
}

inline void writeU32Le(std::byte* Target, uint32_t Value) noexcept
{
    Target[0] = static_cast<std::byte>(Value & 0xFFu);
    Target[1] = static_cast<std::byte>((Value >> 8) & 0xFFu);
    Target[2] = static_cast<std::byte>((Value >> 16) & 0xFFu);
    Target[3] = static_cast<std::byte>(Value >> 24);
}

inline void writeU64Le(std::byte* Target, uint64_t Value) noexcept
{
    writeU32Le(Target, static_cast<uint32_t>(Value & 0xFFFF'FFFFu));
    writeU32Le(Target + 4, static_cast<uint32_t>(Value >> 32));
}

} // namespace impl

} // namespace infra::pkg
