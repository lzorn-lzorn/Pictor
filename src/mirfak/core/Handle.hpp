#pragma once
// ============================================================================
// Handle.hpp — 轻量世代句柄(值语义)与句柄池
// ============================================================================
//
// mirfak 资源句柄采用"索引 + 世代"值语义: 与 infra::GId(全局唯一)不同,
// 渲染器内资源(材质/网格/模板)由各自的 HandlePool 集中持有, 句柄即
// (Index, Epoch), 无全局注册表、无锁、可哈希可比较。世代用于防御
// use-after-free: 槽位复用后 Epoch 递增, 旧句柄立即失效。
//
// 参考 __renderer/rdg 的决策: 帧内瞬态资源连句柄池都不需要(直接 uint32
// 索引 + RDG 集中持有); 本文件面向的是跨帧存活的持久资源。

#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

namespace pictor::mirfak {

inline constexpr uint32_t HandleInvalidIndex = ~0u;

/** @brief 值语义句柄: 索引 + 世代。 */
template <typename Tag>
struct Handle
{
    uint32_t Index{HandleInvalidIndex};
    uint32_t Epoch{0};

    [[nodiscard]] constexpr bool isValid() const noexcept { return Index != HandleInvalidIndex; }
    friend constexpr bool operator==(Handle const&, Handle const&) noexcept = default;
    friend constexpr bool operator<(Handle const& A, Handle const& B) noexcept
    {
        return A.Index != B.Index ? A.Index < B.Index : A.Epoch < B.Epoch;
    }
};

template <typename Tag>
struct HandleHasher
{
    [[nodiscard]] size_t operator()(Handle<Tag> H) const noexcept
    {
        uint64_t const V = (static_cast<uint64_t>(H.Index) << 32) | H.Epoch;
        return static_cast<size_t>(V ^ (V >> 32));
    }
};

/**
 * @brief 世代句柄池: 集中持有 T 的实例, 支持 O(1) 创建/销毁/访问。
 *
 * 约定: T 需可移动构造。get() 返回的指针仅在池存活期间有效;
 * create/destroy 不使其它槽位的指针失效(槽位独立存储)。
 */
template <typename Tag, typename T>
class HandlePool
{
    struct Slot
    {
        std::optional<T> Value;
        uint32_t Epoch{1};   // 分配时从 1 起步, 复用时递增
    };

public:
    [[nodiscard]] Handle<Tag> create(T&& Value)
    {
        uint32_t Index;
        if (!FreeList.empty()) {
            Index = FreeList.back();
            FreeList.pop_back();
        } else {
            Index = static_cast<uint32_t>(Slots.size());
            Slots.emplace_back();
        }
        Slots[Index].Value.emplace(std::move(Value));
        return { Index, Slots[Index].Epoch };
    }

    void destroy(Handle<Tag> H) noexcept
    {
        if (!isAlive(H)) {
            return;
        }
        Slots[H.Index].Value.reset();
        Slots[H.Index].Epoch++;          // 世代推进: 旧句柄失效
        FreeList.push_back(H.Index);
    }

    [[nodiscard]] T* get(Handle<Tag> H) noexcept
    {
        return isAlive(H) ? &*Slots[H.Index].Value : nullptr;
    }

    [[nodiscard]] T const* get(Handle<Tag> H) const noexcept
    {
        return isAlive(H) ? &*Slots[H.Index].Value : nullptr;
    }

    [[nodiscard]] bool isAlive(Handle<Tag> H) const noexcept
    {
        return H.Index < Slots.size() && Slots[H.Index].Value.has_value()
            && Slots[H.Index].Epoch == H.Epoch;
    }

    void clear() noexcept
    {
        for (auto& Slot : Slots) {
            Slot.Value.reset();
            Slot.Epoch++;
        }
        FreeList.clear();
        FreeList.reserve(Slots.size());
        for (uint32_t I = 0; I < Slots.size(); ++I) {
            FreeList.push_back(I);
        }
    }

    [[nodiscard]] size_t size() const noexcept
    {
        return Slots.size() - FreeList.size();
    }

private:
    std::vector<Slot> Slots;
    std::vector<uint32_t> FreeList;
};

} // namespace pictor::mirfak
