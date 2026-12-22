#pragma once
// ============================================================================
// HandlePool.hpp — 世代句柄池(集中持有 T 的实例)
// ============================================================================
//
// 与 infra::ObjectPool 的分工: ObjectPool 是"容器语义 + 迭代器"(erase 复用
// 同下标但无校验, 旧下标静默指向新对象); HandlePool 是"O(1) 随机寻址 +
// 世代校验"——句柄失效是确定性的(返回 nullptr 而非 UB)。二者不合并。
//
// [功能语义]
//   create(T&&)    空闲链表弹槽位复用, 否则追加; 返回 {Index, Epoch}
//   destroy(H)     置空槽位 + Epoch++ + 索引归还空闲链表(旧句柄即刻失效)
//   get(H)         isAlive 三重校验(在界 && 有值 && 世代匹配), 失败返回 nullptr
//   isAlive(H)     同上(仅查询)
//   clear()        全池失效(逐槽 Epoch++ + 重建空闲链表), 不释放槽位存储
//   size()         存活对象数 = 槽位数 - 空闲数
//   复杂度: 全部 O(1); 存储单调增长、从不收缩。
//
// [显式契约]
//   1. 线程契约: 单所有者、无锁 —— 池不是线程安全的, 并发访问须由使用者
//      自行加锁。世代回绕 + 并发 create/destroy 存在 ABA 问题, 不能靠顺手
//      加 mutex 解决, 并发池是另一个结构。
//   2. 指针稳定性: 存活槽位的 T 引用保持有效, 直到下一次【触发存储增长的
//      create】(默认 std::vector 重分配会搬移槽位; 需要增长期稳定引用时
//      传 std::deque —— 元素引用跨增长稳定, 与 ObjectPool 的容器参数化同构)。
//   3. 世代回绕: 单槽位销毁复用 2^32 次后 Epoch 回绕, 旧句柄可"复活"。
//      该计数在实际系统中不可达, 作为已知理论边界声明(不提供 ABA 防护)。
//   4. 序列化边界: 句柄是运行时寻址, 池索引无跨进程意义 —— 不参与 serde,
//      持久身份一律走 infra::GId。
//
// [类型要求]
//   * T 需可移动构造(槽位内 std::optional<T> 原地构造);
//   * Container 为可增长 + 随机访问的序列容器模板(如 std::vector /
//     std::deque), 需支持 emplace_back / operator[] / size。

#include <infra/functions/Handle.hpp>

#include <concepts>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace infra {

template <typename Tag, typename T,
          template <typename, typename> typename Container = std::vector>
class HandlePool
{
    struct Slot
    {
        std::optional<T> Value;
        uint32_t Epoch{1};   // 世代从 1 起步(0 保留作无效标记, 见 Handle)
    };

    using Storage = Container<Slot, std::allocator<Slot>>;

    static_assert(
        std::is_default_constructible_v<Slot>,
        "HandlePool: 槽位必须可默认构造(内部约束)");
    static_assert(
        requires(Storage S, size_t I) { S.emplace_back(); S[I]; S.size(); },
        "HandlePool: Container 需支持 emplace_back / operator[] / size"
        "(如 std::vector / std::deque)");

public:
    using HandleType = Handle<Tag>;
    using ValueType = T;

    /** @brief 创建对象并返回其句柄(空闲槽复用或追加新槽)。
     *  @note 按值接收(左值拷贝/右值移动), 便于传递局部对象。 */
    [[nodiscard]] HandleType create(T Value)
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

    /** @brief 销毁对象: 世代推进使全部旧句柄失效; 无效句柄为 no-op。 */
    void destroy(HandleType HandleValue) noexcept
    {
        if (!isAlive(HandleValue)) {
            return;
        }
        Slots[HandleValue.Index].Value.reset();
        Slots[HandleValue.Index].Epoch++;
        FreeList.push_back(HandleValue.Index);
    }

    /** @brief 按句柄取对象; 句柄失效(悬垂/错池/世代不符)返回 nullptr。 */
    [[nodiscard]] T* get(HandleType HandleValue) noexcept
    {
        return isAlive(HandleValue) ? &*Slots[HandleValue.Index].Value : nullptr;
    }

    [[nodiscard]] T const* get(HandleType HandleValue) const noexcept
    {
        return isAlive(HandleValue) ? &*Slots[HandleValue.Index].Value : nullptr;
    }

    /** @brief 句柄有效性三重校验: 索引在界 && 槽位有值 && 世代匹配。 */
    [[nodiscard]] bool isAlive(HandleType HandleValue) const noexcept
    {
        return HandleValue.Index < Slots.size() && Slots[HandleValue.Index].Value.has_value()
            && Slots[HandleValue.Index].Epoch == HandleValue.Epoch;
    }

    /** @brief 全池失效(逐槽世代推进 + 重建空闲链表), 槽位存储保留。 */
    void clear() noexcept
    {
        for (Slot& S : Slots) {
            S.Value.reset();
            S.Epoch++;
        }
        FreeList.clear();
        FreeList.reserve(Slots.size());
        for (uint32_t I = 0; I < Slots.size(); ++I) {
            FreeList.push_back(I);
        }
    }

    /** @brief 存活对象数(槽位数 - 空闲数)。 */
    [[nodiscard]] size_t size() const noexcept
    {
        return Slots.size() - FreeList.size();
    }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

    /** @brief 逐存活对象回调遍历(非 const; 回调可修改对象)。
     *  @tparam Callback 接受 T& 的可调用对象
     *  @note 遍历期间不得调用本池的 create/destroy/clear(结构变更会破坏
     *        遍历前提); 池的线程契约不变(仅单所有者调用, 回调内容由调用方
     *        自行保证线程安全)。
     */
    template <typename Callback>
        requires std::invocable<Callback, T&>
    void doForEachAlive(Callback&& CallbackValue)
    {
        for (Slot& SlotValue : Slots) {
            if (SlotValue.Value.has_value()) {
                CallbackValue(*SlotValue.Value);
            }
        }
    }

private:
    Storage Slots;
    std::vector<uint32_t> FreeList;
};

} // namespace infra
