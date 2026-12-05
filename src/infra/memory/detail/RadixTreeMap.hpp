//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_RADOXTREEMAP_HPP
#define PICTOR_RADOXTREEMAP_HPP

/**
 * @notice: RadixTreeMap 三层基树: 其核心思路是不比较键, 而是把键的比特位切片, 每一片直接当作数组下标.
 * 将36位归一化的键切成三段(16+10+10) 每段作为一层数组索引, 这样三层嵌套就先相当于一条树上路径.
 *
 *   [ Level0Bits ][ Level1Bits ][ Level2Bits ]
 *
 *      L0 选中 Root 里的一个槽
 *      L1 选中该 Level1 节点的一个子槽
 *      L2 选中该 Level2 节点的一个 value 槽
 *
 * 其核心优势在于:
 * - 不存在 hash 运算
 * - 不存在分支预测失败
 * - 高密度存储
 * - **不分配堆内存**
 *  RadixTreeMap
 *  ├─ Root[65536]                  ← 顶层数组，每槽一个 Level1Node*
 *  │     └─ Level1Node*  ─────────┐
 *  │                              ▼
 *  │                    Level1Node
 *  │                    ├─ Children[1024]    ← 每槽一个 Level2Node*
 *  │                    ├─ ChildPresent[1024] ← 位图：哪些槽有效
 *  │                    └─ UsedCount
 *  │                              └─ Level2Node* ──┐
 *  │                                               ▼
 *  │                                     Level2Node
 *  │                                     ├─ Values[1024]       ← 真实值
 *  │                                     ├─ ValuePresent[1024] ← 位图：哪些槽有效
 *  │                                     └─ UsedCount
 *
 *  分片解码:
 *  Normalized = Key >> KeyShift                 // 归一化，如页号
 *  L2Index    = Normalized         & 0x3FF      // 低 10 位
 *  L1Index    = (Normalized >> 10) & 0x3FF      // 中 10 位
 *  L0Index    = (Normalized >> 20) & 0xFFFF     // 高 16 位
 *
 *  例如: Key = 0xABCDE23456 把这个十六进制转换为二进制, 取其 16, 10, 10 得到:
 *      L0 = 0xABCD    L1 = 0x2E8    L2 = 0x145
 *
 */

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <type_traits>
#include <limits>
#include <array>


namespace pictor::infra::impl
{

template <
    typename KeyType,
    typename ValueType,
    size_t KeyShift = 0,
    size_t Level0Bits = 16,
    size_t Level1Bits = 10,
    size_t Level2Bits = 10,
    size_t Level1NodeCapacity = 64,
    size_t Level2NodeCapacity = 512>
class RadixTreeMap
{
public:
    using UnsignedKey = std::make_unsigned_t<KeyType>;

    static_assert(std::is_integral_v<KeyType> && !std::is_same_v<KeyType, bool>,
        "KeyType must be a non-bool integral type.");
    static_assert(std::is_trivially_copyable_v<ValueType>,
        "ValueType must be trivially copyable.");
    static_assert(std::is_trivially_destructible_v<ValueType>,
        "ValueType must be trivially destructible.");
    static_assert(std::is_trivially_default_constructible_v<ValueType>,
        "ValueType must be trivially default constructible.");
    static_assert(Level0Bits > 0 && Level1Bits > 0 && Level2Bits > 0,
        "All radix levels must be non-zero.");
    static_assert(Level1NodeCapacity > 0 && Level2NodeCapacity > 0,
        "Pool capacities must be non-zero.");

    static constexpr size_t KeyBits      = std::numeric_limits<UnsignedKey>::digits;
    static constexpr size_t IndexedBits  = Level0Bits + Level1Bits + Level2Bits;

    static_assert(KeyShift + IndexedBits <= KeyBits,
        "Radix layout exceeds key width after shift.");
    static_assert(Level0Bits < std::numeric_limits<size_t>::digits, "Level0Bits too large for size_t.");
    static_assert(Level1Bits < std::numeric_limits<size_t>::digits, "Level1Bits too large for size_t.");
    static_assert(Level2Bits < std::numeric_limits<size_t>::digits, "Level2Bits too large for size_t.");

    static constexpr size_t Level0Size = size_t{1} << Level0Bits;
    static constexpr size_t Level1Size = size_t{1} << Level1Bits;
    static constexpr size_t Level2Size = size_t{1} << Level2Bits;

    static constexpr uint64_t Level0Mask = (uint64_t{1} << Level0Bits) - 1;
    static constexpr uint64_t Level1Mask = (uint64_t{1} << Level1Bits) - 1;
    static constexpr uint64_t Level2Mask = (uint64_t{1} << Level2Bits) - 1;

    enum class InsertResult : uint8_t
    {
        Inserted,       // 键不存在，已插入
        Replaced,       // 键存在，已覆盖（insertOrAssign / assign）
        AlreadyExists,  // 键存在，未修改（insert）
        Missing,        // 键不存在，未修改（assign）
        OutOfRange,     // 键超出可索引位宽
        PoolExhausted,  // 节点池容量耗尽
    };

    RadixTreeMap() = default;
    RadixTreeMap(const RadixTreeMap&) = delete;
    RadixTreeMap& operator=(const RadixTreeMap&) = delete;

    // -------------------- 写入 --------------------

    /** 仅在键不存在时插入；存在时不修改，返回 AlreadyExists */
    [[nodiscard]] InsertResult insert(KeyType Key, ValueType Value) noexcept
    {
        return insertImpl<false>(Key, Value);
    }

    /** 插入或覆盖 */
    [[nodiscard]] InsertResult insertOrAssign(KeyType Key, ValueType Value) noexcept
    {
        return insertImpl<true>(Key, Value);
    }

    /** 仅在键存在时赋值；不存在时不修改，返回 Missing */
    [[nodiscard]] InsertResult assign(KeyType Key, ValueType Value) noexcept
    {
        size_t L0 = 0, L1 = 0, L2 = 0;
        if (!decodeKey(Key, L0, L1, L2))
        {
            ++KeyOutOfRangeFailureCount;
            return InsertResult::OutOfRange;
        }

        Level1Node* L1Slot = Root[L0];
        if (!L1Slot || !L1Slot->ChildPresent[L1])
            return InsertResult::Missing;

        Level2Node* L2Slot = L1Slot->Children[L1];
        if (!L2Slot || !L2Slot->ValuePresent[L2])
            return InsertResult::Missing;

        L2Slot->Values[L2] = Value;
        return InsertResult::Replaced;
    }

    // -------------------- 删除 --------------------

    bool erase(KeyType Key) noexcept
    {
        size_t L0 = 0, L1 = 0, L2 = 0;
        if (!decodeKey(Key, L0, L1, L2)) return false;

        Level1Node*& L1Slot = Root[L0];
        if (!L1Slot || !L1Slot->ChildPresent[L1]) return false;

        Level2Node* L2Slot = L1Slot->Children[L1];
        if (!L2Slot || !L2Slot->ValuePresent[L2]) return false;

        L2Slot->ValuePresent[L2] = false;
        --L2Slot->UsedCount;
        --Size;

        if (L2Slot->UsedCount == 0)
        {
            Level2Pool.release(L2Slot);
            L1Slot->Children[L1] = nullptr;
            L1Slot->ChildPresent[L1] = false;
            --L1Slot->UsedCount;
        }

        if (L1Slot->UsedCount == 0)
        {
            Level1Pool.release(L1Slot);
            L1Slot = nullptr;
        }

        return true;
    }

    void clear() noexcept
    {
        for (Level1Node*& L1Slot : Root)
        {
            if (!L1Slot) continue;

            // 用位图遍历，Children 里可能残留脏指针
            for (size_t I = 0; I < Level1Size; ++I)
            {
                if (L1Slot->ChildPresent[I])
                {
                    Level2Pool.release(L1Slot->Children[I]);
                    L1Slot->Children[I] = nullptr;
                }
            }

            Level1Pool.release(L1Slot);
            L1Slot = nullptr;
        }

        Size = 0;
    }

    // -------------------- 读取 --------------------

    [[nodiscard]] ValueType* find(KeyType Key) noexcept
    {
        size_t L0 = 0, L1 = 0, L2 = 0;
        if (!decodeKey(Key, L0, L1, L2)) return nullptr;

        Level1Node* L1Slot = Root[L0];
        if (!L1Slot || !L1Slot->ChildPresent[L1]) return nullptr;

        Level2Node* L2Slot = L1Slot->Children[L1];
        if (!L2Slot || !L2Slot->ValuePresent[L2]) return nullptr;

        return &L2Slot->Values[L2];
    }

    [[nodiscard]] const ValueType* find(KeyType Key) const noexcept
    {
        size_t L0 = 0, L1 = 0, L2 = 0;
        if (!decodeKey(Key, L0, L1, L2)) return nullptr;

        const Level1Node* L1Slot = Root[L0];
        if (!L1Slot || !L1Slot->ChildPresent[L1]) return nullptr;

        const Level2Node* L2Slot = L1Slot->Children[L1];
        if (!L2Slot || !L2Slot->ValuePresent[L2]) return nullptr;

        return &L2Slot->Values[L2];
    }

    [[nodiscard]] bool contains(KeyType Key) const noexcept
    {
        return find(Key) != nullptr;
    }

    /** 批量场景可选：提前把三级路径拉进缓存 */
    void prefetch(KeyType Key) const noexcept
    {
        size_t L0 = 0, L1 = 0, L2 = 0;
        if (!decodeKey(Key, L0, L1, L2)) return;

        const Level1Node* L1Slot = Root[L0];
        if (!L1Slot) return;

#if defined(__GNUC__) || defined(__clang__)
        __builtin_prefetch(&L1Slot->Children[L1], 0, 1);
#elif defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
        _mm_prefetch(reinterpret_cast<const char*>(&L1Slot->Children[L1]), _MM_HINT_T1);
#endif

        if (!L1Slot->ChildPresent[L1]) return;

        const Level2Node* L2Slot = L1Slot->Children[L1];
        if (!L2Slot) return;

#if defined(__GNUC__) || defined(__clang__)
        __builtin_prefetch(&L2Slot->Values[L2], 0, 1);
#elif defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
        _mm_prefetch(reinterpret_cast<const char*>(&L2Slot->Values[L2]), _MM_HINT_T1);
#endif
    }

    // -------------------- 观测 --------------------

    void resetStatistics() noexcept
    {
        PoolExhaustionFailureCount = 0;
        KeyOutOfRangeFailureCount = 0;
    }

    [[nodiscard]] size_t size() const noexcept { return Size; }
    [[nodiscard]] bool empty() const noexcept { return Size == 0; }

    [[nodiscard]] size_t getLevel1NodesCapacity() const noexcept { return Level1Pool.capacity(); }
    [[nodiscard]] size_t getLevel1NodesUsed() const noexcept { return Level1Pool.used(); }
    [[nodiscard]] size_t getLevel2NodesCapacity() const noexcept { return Level2Pool.capacity(); }
    [[nodiscard]] size_t getLevel2NodesUsed() const noexcept { return Level2Pool.used(); }

    [[nodiscard]] size_t getPoolExhaustionFailureCount() const noexcept { return PoolExhaustionFailureCount; }
    [[nodiscard]] size_t getKeyOutOfRangeFailureCount() const noexcept { return KeyOutOfRangeFailureCount; }

private:
    // ---------------- 节点定义 ----------------

    struct Level2Node
    {
        Level2Node* PoolNext = nullptr;
        // 仅 ValuePresent 为 true 的槽保证已初始化；其余槽内容未定义，不读取
        std::array<ValueType, Level2Size> Values;
        std::bitset<Level2Size> ValuePresent{};
        size_t UsedCount = 0;

        void reset() noexcept
        {
            ValuePresent.reset();
            UsedCount = 0;
        }
    };

    struct Level1Node
    {
        Level1Node* PoolNext = nullptr;
        // 仅 ChildPresent 为 true 的槽保证有效；其余槽未定义，不读取
        std::array<Level2Node*, Level1Size> Children;
        std::bitset<Level1Size> ChildPresent{};
        size_t UsedCount = 0;

        void reset() noexcept
        {
            ChildPresent.reset();
            UsedCount = 0;
        }
    };

    // ---------------- 定长节点池 ----------------

    template <typename NodeType, size_t Capacity>
    class FixedNodePool
    {
    public:
        static_assert(Capacity > 0, "Pool capacity must be non-zero.");

        FixedNodePool() { reset(); }

        FixedNodePool(const FixedNodePool&) = delete;
        FixedNodePool& operator=(const FixedNodePool&) = delete;

        [[nodiscard]] NodeType* acquire() noexcept
        {
            if (!FreeList) [[unlikely]]
                return nullptr;

            NodeType* Node = FreeList;
            FreeList = Node->PoolNext;
            Node->PoolNext = nullptr;
            --FreeCount;
            // 节点在 release 时已 reset 过，这里不再 reset
            return Node;
        }

        void release(NodeType* Node) noexcept
        {
            if (!Node) [[unlikely]]
                return;

            Node->reset();
            Node->PoolNext = FreeList;
            FreeList = Node;
            ++FreeCount;
        }

        [[nodiscard]] size_t capacity() const noexcept {
            return Capacity;
        }

        [[nodiscard]] size_t freeCount() const noexcept {
            return FreeCount;
        }

        [[nodiscard]] size_t used() const noexcept {
            return Capacity - FreeCount;
        }

    private:
        void reset() noexcept
        {
            FreeList = nullptr;
            FreeCount = 0;
            for (NodeType& Node : Storage)
            {
                Node.reset();
                Node.PoolNext = FreeList;
                FreeList = &Node;
                ++FreeCount;
            }
        }

        // 默认初始化 Storage：只让 bitset 走默认成员初始化，避免 Values/Children 被零填充
        std::array<NodeType, Capacity> Storage;
        NodeType *FreeList = nullptr;
        size_t FreeCount   = 0;
    };

    // ---------------- 键解码 ----------------

    [[nodiscard]] static bool decodeKey(
        KeyType Key,
        size_t& OutLevel0,
        size_t& OutLevel1,
        size_t& OutLevel2) noexcept
    {
        const UnsignedKey Normalized = static_cast<UnsignedKey>(static_cast<UnsignedKey>(Key) >> KeyShift);

        // 仅当 IndexedBits < KeyBits 时 Shift 才安全；否则所有键都自然落入索引范围
        if constexpr (IndexedBits < KeyBits)
        {
            if ((Normalized >> IndexedBits) != 0)
                return false;
        }

        OutLevel2 = static_cast<size_t>(Normalized & Level2Mask);
        OutLevel1 = static_cast<size_t>((Normalized >> Level2Bits) & Level1Mask);
        OutLevel0 = static_cast<size_t>((Normalized >> (Level2Bits + Level1Bits)) & Level0Mask);
        return true;
    }

    // ---------------- 插入实现 ----------------

    template <bool Overwrite>
    [[nodiscard]] InsertResult insertImpl(KeyType Key, ValueType Value) noexcept
    {
        size_t L0 = 0, L1 = 0, L2 = 0;
        if (!decodeKey(Key, L0, L1, L2))
        {
            ++KeyOutOfRangeFailureCount;
            return InsertResult::OutOfRange;
        }

        Level1Node*& L1Slot = Root[L0];
        bool AllocatedL1 = false;
        if (!L1Slot)
        {
            L1Slot = Level1Pool.acquire();
            if (!L1Slot)
            {
                ++PoolExhaustionFailureCount;
                return InsertResult::PoolExhausted;
            }
            AllocatedL1 = true;
        }

        Level2Node* L2Slot = nullptr;
        if (L1Slot->ChildPresent[L1])
        {
            L2Slot = L1Slot->Children[L1];
        }
        else
        {
            L2Slot = Level2Pool.acquire();
            if (!L2Slot)
            {
                ++PoolExhaustionFailureCount;
                // 回滚刚分配的 Level1
                if (AllocatedL1 && L1Slot->UsedCount == 0)
                {
                    Level1Pool.release(L1Slot);
                    L1Slot = nullptr;
                }
                return InsertResult::PoolExhausted;
            }
            L1Slot->Children[L1] = L2Slot;
            L1Slot->ChildPresent[L1] = true;
            ++L1Slot->UsedCount;
        }

        if (!L2Slot->ValuePresent[L2])
        {
            L2Slot->Values[L2] = Value;
            L2Slot->ValuePresent[L2] = true;
            ++L2Slot->UsedCount;
            ++Size;
            return InsertResult::Inserted;
        }

        if constexpr (Overwrite)
        {
            L2Slot->Values[L2] = Value;
            return InsertResult::Replaced;
        }
        else
        {
            return InsertResult::AlreadyExists;
        }
    }

    // ---------------- 状态 ----------------

    std::array<Level1Node*, Level0Size> Root{};
    FixedNodePool<Level1Node, Level1NodeCapacity> Level1Pool;
    FixedNodePool<Level2Node, Level2NodeCapacity> Level2Pool;
    size_t Size = 0;
    size_t PoolExhaustionFailureCount = 0;
    size_t KeyOutOfRangeFailureCount = 0;
};

}


#endif //PICTOR_RADOXTREEMAP_HPP
