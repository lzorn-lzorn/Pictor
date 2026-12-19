#pragma once
// ============================================================================
// Handle.hpp — 轻量世代句柄(值语义)
// ============================================================================
//
// "索引 + 世代"的 64 位值句柄: 与 infra::GId(128 位 GUID)分工如下 ——
//   * GId   : 跨系统/跨会话的持久身份(资产引用、序列化), 不参与运行时寻址;
//   * Handle: 进程内、池内、运行时的短命寻址(资源槽位), 不持久化、不跨进程。
//
// 世代(Epoch)是防御字段: 不参与寻址, 只用于失效检测 —— 槽位复用后 Epoch
// 递增, 旧句柄即刻失效, 把悬垂句柄的 UB 变成可检测的无效句柄。
//
// 约定:
//   * 默认构造 = 无效句柄(Index = HandleInvalidIndex, Epoch = 0);
//   * 槽位世代从 1 起步(Epoch = 0 保留作无效标记, 见 HandlePool);
//   * 句柄可哈希、可比较、可平凡拷贝, 适合存进数组/unordered 容器;
//   * 帧内瞬态资源不需要本结构(直接 uint32 索引 + 集中持有即可), 本结构
//     面向跨帧存活的持久资源。

#include <cstddef>
#include <cstdint>
#include <functional>   // std::hash 主模板(特化前必须可见)

namespace infra {

inline constexpr uint32_t HandleInvalidIndex = ~0u;

/** @brief 值语义句柄: 索引 + 世代。Tag 用于类型化区分(空结构即可)。 */
template <typename Tag>
struct Handle
{
    uint32_t Index{HandleInvalidIndex};
    uint32_t Epoch{0};

    [[nodiscard]] constexpr bool isValid() const noexcept { return Index != HandleInvalidIndex; }
    friend constexpr bool operator==(Handle const&, Handle const&) noexcept = default;
    friend constexpr bool operator<(Handle const& Left, Handle const& Right) noexcept
    {
        return Left.Index != Right.Index ? Left.Index < Right.Index
                                         : Left.Epoch < Right.Epoch;
    }
};

/** @brief 句柄哈希(直接混用 Index/Epoch 64 位; 供 unordered 容器)。 */
template <typename Tag>
struct HandleHasher
{
    [[nodiscard]] size_t operator()(Handle<Tag> HandleValue) const noexcept
    {
        uint64_t const Combined = (static_cast<uint64_t>(HandleValue.Index) << 32) | HandleValue.Epoch;
        return static_cast<size_t>(Combined ^ (Combined >> 32));
    }
};

} // namespace infra

namespace std {

/** @brief 使 Handle 可直接用于 std::unordered_map/set 等标准容器。 */
template <typename Tag>
struct hash<infra::Handle<Tag>>
{
    [[nodiscard]] size_t operator()(infra::Handle<Tag> HandleValue) const noexcept
    {
        return infra::HandleHasher<Tag>{}(HandleValue);
    }
};

} // namespace std
