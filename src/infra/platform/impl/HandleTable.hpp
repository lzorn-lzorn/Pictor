// HandleTable.hpp — 代际句柄表(内部工具): 防 ABA 的不透明句柄分配与回收.
//
// 句柄编码: uint32 = 索引(低 20 位) | 代数(高 12 位). 释放时代数 +1,
// 旧句柄立即失效(哪怕索引被复用), 防止"悬空句柄误中复用对象"的 ABA 问题.
// InvalidWindow / InvalidMonitor / InvalidSurface = 0xFFFFFFFF 天然无效
// (代数 0xFFF 永远匹配不上初始代数).

#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace infra::platform {

/**
 * @brief 代际句柄表: 为不透明值分配/回收防 ABA 句柄.
 * @tparam ValueType 槽位存储值(须默认构造 + 移动构造)
 */
template <typename ValueType>
class HandleTable {
public:
    HandleTable() = default;

    /**
     * @brief 插入值并返回新句柄.
     * @param Value 槽位值
     * @return 新句柄(索引 | 代数); 容量耗尽(约 2^20)时返回 0xFFFFFFFF 视为无效.
     */
    uint32_t insert(ValueType Value) {
        uint32_t const Index = findFreeIndex();
        if (Index == InvalidIndex) {
            return InvalidIndex;
        }
        uint32_t Generation = Slots[Index].Generation + 1;
        if (Generation == 0 || Generation == GenerationMask) {
            Generation = 1;  // 代数回绕, 跳过 0(0 保留给空槽)
        }
        Slots[Index] = Slot{Generation, true, std::move(Value)};
        return (Generation << IndexBits) | Index;
    }

    /**
     * @brief 句柄是否有效.
     * @param Handle 句柄
     */
    [[nodiscard]] bool isValid(uint32_t Handle) const noexcept {
        return lookup(Handle) != nullptr;
    }

    /**
     * @brief 取句柄对应值(可变).
     * @param Handle 句柄
     * @return 值指针; 句柄无效返回 nullptr.
     */
    [[nodiscard]] ValueType *get(uint32_t Handle) noexcept {
        Slot *SlotPtr = lookup(Handle);
        return SlotPtr ? &SlotPtr->Value : nullptr;
    }

    /**
     * @brief 取句柄对应值(只读).
     * @param Handle 句柄
     * @return 值指针; 句柄无效返回 nullptr.
     */
    [[nodiscard]] ValueType const *get(uint32_t Handle) const noexcept {
        Slot const *SlotPtr = lookup(Handle);
        return SlotPtr ? &SlotPtr->Value : nullptr;
    }

    /**
     * @brief 释放句柄(代数 +1, 旧句柄立即失效).
     * @param Handle 句柄
     * @return 句柄有效返回 true.
     */
    bool erase(uint32_t Handle) noexcept {
        Slot *SlotPtr = lookup(Handle);
        if (!SlotPtr) {
            return false;
        }
        SlotPtr->Alive = false;
        ++SlotPtr->Generation;
        if (SlotPtr->Generation == 0) {
            SlotPtr->Generation = 1;
        }
        return true;
    }

    /**
     * @brief 遍历全部有效句柄对(句柄, 值引用); 遍历中修改表结构是未定义行为.
     * @param Callback 回调: void(uint32_t Handle, ValueType& Value)
     */
    template <typename Func>
    void forEachValid(Func&& Callback) {
        for (uint32_t Index = 0; Index < Slots.size(); ++Index) {
            Slot &SlotRef = Slots[Index];
            if (SlotRef.Alive) {
                Callback((SlotRef.Generation << IndexBits) | Index, SlotRef.Value);
            }
        }
    }

    /**
     * @brief 模板同款遍历的只读版本.
     * @param Callback 回调: void(uint32_t Handle, ValueType const& Value)
     */
    template <typename Func>
    void forEachValid(Func&& Callback) const {
        for (uint32_t Index = 0; Index < Slots.size(); ++Index) {
            Slot const &SlotRef = Slots[Index];
            if (SlotRef.Alive) {
                Callback((SlotRef.Generation << IndexBits) | Index, SlotRef.Value);
            }
        }
    }

    /// @brief 清空全部槽位(所有句柄立即失效).
    void clear() noexcept {
        Slots.clear();
        FreeHint = 0;
    }

private:
    static constexpr uint32_t IndexBits      = 20;
    static constexpr uint32_t GenerationBits = 12;
    static constexpr uint32_t IndexMask      = (1u << IndexBits) - 1;
    static constexpr uint32_t GenerationMask = (1u << GenerationBits) - 1;
    static constexpr uint32_t InvalidIndex   = 0xFFFFFFFFu;  // 与 Infra 的无效句柄常量一致

    struct Slot {
        uint32_t  Generation{0};
        bool      Alive{false};
        ValueType Value{};
    };

    [[nodiscard]] Slot *lookup(uint32_t Handle) noexcept {
        uint32_t const Index      = Handle & IndexMask;
        uint32_t const Generation = Handle >> IndexBits;
        if (Index >= Slots.size()) {
            return nullptr;
        }
        Slot &SlotRef = Slots[Index];
        if (!SlotRef.Alive || SlotRef.Generation != Generation) {
            return nullptr;
        }
        return &SlotRef;
    }

    [[nodiscard]] Slot const *lookup(uint32_t Handle) const noexcept {
        return const_cast<HandleTable *>(this)->lookup(Handle);
    }

    uint32_t findFreeIndex() {
        // 优先复用: 从上次回收位置起扫描空槽
        if (FreeHint < Slots.size()) {
            for (uint32_t Index = FreeHint; Index < Slots.size(); ++Index) {
                if (!Slots[Index].Alive) {
                    FreeHint = Index + 1;
                    return Index;
                }
            }
        }
        for (uint32_t Index = 0; Index < FreeHint; ++Index) {
            if (!Slots[Index].Alive) {
                FreeHint = Index + 1;
                return Index;
            }
        }
        // 全部占用: 扩容(受 IndexBits 上限约束)
        if (Slots.size() >= (1u << IndexBits)) {
            return InvalidIndex;
        }
        Slots.emplace_back();
        FreeHint = static_cast<uint32_t>(Slots.size());
        return FreeHint - 1;
    }

    std::vector<Slot> Slots;
    uint32_t          FreeHint{0};
};

} // namespace infra::platform
