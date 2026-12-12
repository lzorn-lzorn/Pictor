// Event.hpp — 事件类型系统:编译期约束、无 RTTI 类型注册表、128B 事件包。
//
// 时机模型(编译期 / 运行期分工):
//   编译期 —— 事件身份(模板参数)、约束检查(event / interruptible_event concept)、
//            内联 vs 池化、可中断回调签名适配;
//   运行期 —— 稠密索引:首次接触时经函数局部静态分配【仅一次】,此后恒定,
//            热路径只读数字,永不比较字符串。
//
// 多总线修正:事件类型获得全局稠密索引,每个总线用该索引寻址【自己的】表头数组,
// 支持任意数量的总线实例而互不串表。
//
// 无 RTTI:类型名来自编译器内建宏(infra/event/impl/TypeName.hpp),
// 不使用 typeid / dynamic_cast(-fno-rtti 兼容)。
//
// Created by Lzorn on 2026/12/5.

#ifndef PICTOR_EVENT_HPP
#define PICTOR_EVENT_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <infra/event/detail/TypeName.hpp>

namespace infra {

// ---- 编译期约束 ----
template <typename EventType>
concept event = std::is_nothrow_move_constructible_v<EventType>
    && std::is_nothrow_move_assignable_v<EventType>  // inbox 队列: 认领后移动构造与移动赋值都会发生, 均须无抛
    && !std::is_polymorphic_v<EventType>   // 禁止使用虚函数
    && alignof(EventType) <= 16            // 内联缓冲 / 池槽位的对齐上限
    && (sizeof(EventType) >= 1 && sizeof(EventType) <= 1024);

// 可中断事件(输入路由类):事件类型声明 static constexpr bool IsInterruptible = true;
// 回调签名自动适配为 void(const E&, bool& Consumed),任一订阅者置位即停止后续扇出。
template <class EventType>
concept interruptible_event =
    requires { EventType::IsInterruptible; } && EventType::IsInterruptible;

// ---- 布局常量 ----
inline constexpr size_t   InlineSize    = 96;    // ≤96B 内联,零分配
inline constexpr size_t   MaxPayloadSize = 1024; // 超大事件上限(池槽位大小)
inline constexpr uint32_t InboxCapacity = 2048;  // 跨线程队列容量(编译期常量,须 2 的幂)
inline constexpr uint32_t EmptyNodeIndex = 0xFFFFFFFFu;
inline constexpr uint8_t  ConsumedFlag = 0x1u;   // 可中断事件:已消费,停止扇出
inline constexpr uint8_t  PooledFlag   = 0x2u;   // 负载在超大池中

// ---- 类型注册表:名字与索引的双向映射 + 负载析构分派(全部冷路径) ----
class EventTypeRegistry {
public:
    static EventTypeRegistry& instance() {
        static EventTypeRegistry Registry;
        return Registry;
    }

    // 注册事件类型,返回全局稠密索引。每类型仅调用一次(线程安全)。
    uint32_t acquire(std::string_view Name, void (*DestroyFn)(void*)) {
        std::lock_guard Lock(Mutex);
        const uint32_t Idx = static_cast<uint32_t>(Names.size());
        Names.emplace_back(Name);
        DestroyFns.push_back(DestroyFn);
        return Idx;
    }

    // 调试显示 / 日志:idx → 名字(拷贝返回: 与并发首次注册的 vector 扩容互斥,
    // 调用方拿到的是稳定副本, 不再持有指向注册表内部的悬空视图)。
    [[nodiscard]] std::string nameOf(uint32_t Idx) const {
        std::lock_guard Lock(Mutex);
        return Idx < Names.size() ? Names[Idx] : std::string("?");
    }

    // 析构事件负载(平凡类型为 no-op)。加锁与注册表扩容互斥; 事件包派发/
    // 归还路径已改为构造时捕获函数指针, 不再经过本方法(保留供外部兼容)。
    void destroy(uint32_t Idx, void* Payload) const noexcept {
        std::lock_guard Lock(Mutex);
        DestroyFns[Idx](Payload);
    }

    [[nodiscard]] size_t typeCount() const noexcept {
        std::lock_guard Lock(Mutex);
        return Names.size();
    }

    // 按名字查索引(线性扫描;脚本动态事件接入时可换哈希表)。
    [[nodiscard]] uint32_t find(std::string_view Name) const {
        std::lock_guard Lock(Mutex);
        for (uint32_t Idx = 0; Idx < Names.size(); ++Idx) {
            if (Names[Idx] == Name) {
                return Idx;
            }
        }
        return EmptyNodeIndex;
    }

private:
    mutable std::mutex Mutex;
    std::vector<std::string> Names;
    std::vector<void (*)(void*)> DestroyFns;
};

// 每事件类型的负载析构(编译期生成;平凡类型退化为空操作)。
template <class EventType>
void destroyPayload(void* Payload) noexcept {
    if constexpr (!std::is_trivially_destructible_v<EventType>) {
        std::destroy_at(static_cast<EventType*>(Payload));
    }
}

// 每事件类型的负载移动构造(编译期生成;平凡可拷贝类型由事件包整体字节复制
// 接管, 不装此钩子)。
template <class EventType>
void moveConstructPayload(void* Dst, void* Src) noexcept {
    std::construct_at(static_cast<EventType*>(Dst), std::move(*static_cast<EventType*>(Src)));
}

// 每个事件类型一份:编译期元数据 + 运行期一次性索引。
template <class EventType>
struct EventMetaInfo {
    static constexpr bool IsInterruptible = interruptible_event<EventType>;
    static constexpr bool IsInlineSize    = sizeof(EventType) <= InlineSize;

    // 运行期确定、但只确定一次;之后每次调用返回同一常量值。
    [[nodiscard]] static uint32_t index() noexcept {
        static const uint32_t Idx = EventTypeRegistry::instance().acquire(
            detail::stripTypeName(detail::typeName<EventType>()), &destroyPayload<EventType>);
        return Idx;
    }
};

// ---- 事件包:固定布局,小对象内联零分配 ----
// 生命周期类型擦除: 构造时从 EventMetaInfo 捕获 MoveCtor/Dtor 函数指针,
// 此后移动 / 析构 / 派发 / 归还全程不查注册表(派发路径零注册表访问)。
// 移动语义:
//   * 内联负载 —— 逐字节接管头部与内联存储后, 经 MoveCtor 在目标原位移动
//                 构造; 源保留已移动对象(其析构仍有效, 由源自身 Dtor 负责);
//   * 池化负载 —— 对象驻留池槽位(地址稳定), 移动即所有权整体转移(对象原地
//                 不动), 源被置空 —— 不再持有池槽, 杜绝双释放。
// 析构仅销毁负载; 池槽归还由 EventBus::release 在销毁后另行完成(总线析构时
// 先排空队列再销毁池, 兜底路径不归还槽位亦安全 —— 池随总线整体消亡)。
struct alignas(16) EventPacket {
    uint32_t  TypeIndex   = 0;    // 全局稠密事件索引
    uint16_t  PayloadSize = 0;    // sizeof(E),调试/断言用
    uint8_t   Flags       = 0;    // bit0: Consumed   bit1: Pooled(超大)
    uint8_t   Padding     = 0;
    uint64_t  Seq         = 0;    // flush 排空时盖章;立即 emit 不盖
    std::byte InlineStorage[InlineSize];
    // 超大事件(Pooled = 1):InlineStorage[0..7] 存负载指针(超大池槽位地址稳定),
    //                     InlineStorage[8..11] 存池槽位号(归还用)。

    // 类型擦除生命周期钩子(构造时捕获;平凡类型为 nullptr,零开销)
    void (*MoveCtor)(void* Dst, void* Src) noexcept = nullptr;
    void (*Dtor)(void*) noexcept                    = nullptr;

    EventPacket()                                 = default;
    EventPacket(EventPacket const&)               = delete;
    EventPacket& operator=(EventPacket const&)    = delete;

    EventPacket(EventPacket&& Other) noexcept { moveTakeOver(Other); }
    EventPacket& operator=(EventPacket&& Other) noexcept {
        if (this != &Other) {
            destroySelf();
            moveTakeOver(Other);
        }
        return *this;
    }
    ~EventPacket() { destroySelf(); }

    // 销毁自身负载并清空生命周期钩子(不归还池槽: 归还需访问池实例, 由
    // EventBus::release 完成; 此处保证负载被正确析构、包可安全复用/析构)。
    void destroySelf() noexcept {
        if (Dtor != nullptr) {
            Dtor(payload());
            Dtor      = nullptr;
            MoveCtor  = nullptr;
        }
        Flags = 0;
    }

    void setPooled(void* Payload, uint32_t Slot) noexcept {
        std::memcpy(InlineStorage, &Payload, sizeof(Payload));
        std::memcpy(InlineStorage + 8, &Slot, sizeof(Slot));
    }
    [[nodiscard]] void* pooledPayload() const noexcept {
        void* Payload = nullptr;
        std::memcpy(&Payload, InlineStorage, sizeof(Payload));
        return Payload;
    }
    [[nodiscard]] uint32_t pooledSlot() const noexcept {
        uint32_t Slot = 0;
        std::memcpy(&Slot, InlineStorage + 8, sizeof(Slot));
        return Slot;
    }
    // 负载定位:池化事件取池槽位,否则取内联缓冲。
    [[nodiscard]] void* payload() noexcept {
        return (Flags & PooledFlag) ? pooledPayload() : static_cast<void*>(InlineStorage);
    }

private:
    void moveTakeOver(EventPacket& Other) noexcept {
        // 头部 + 内联存储逐字节接管(含池化指针/槽号与生命周期钩子)
        std::memcpy(static_cast<void*>(this), static_cast<const void*>(&Other),
                    sizeof(EventPacket));
        if ((Flags & PooledFlag) != 0) {
            // 池化负载所有权整体转移: 对象原地不动, 源置空(不再触碰池槽)
            Other.Flags     = 0;
            Other.MoveCtor  = nullptr;
            Other.Dtor      = nullptr;
        } else if (MoveCtor != nullptr) {
            // 内联负载: 目标原位移动构造; 源保留已移动对象, 其析构仍有效
            MoveCtor(payload(), Other.payload());
        }
    }
};
static_assert(sizeof(EventPacket) == 128,
              "EventPacket 布局:16B 头 + 96B 内联 + 16B 生命周期钩子,alignas(16)");
static_assert(std::is_nothrow_move_constructible_v<EventPacket>);
static_assert(std::is_nothrow_move_assignable_v<EventPacket>);

// ---- 订阅节点(驻留 ObjectPool;链表链接用池下标,重分配零失效) ----
// 注:代数(防令牌 ABA)不放在节点内 —— 槽位被 ObjectPool 复用重建时字段会重置,
//     必须由总线侧并行维护 Generations 数组,见 EventBus.hpp。
struct SubscriptNode {
    uint32_t Next      = EmptyNodeIndex;
    uint32_t Prev      = EmptyNodeIndex;
    uint32_t TypeIndex = 0;
    void (*Fn)(EventPacket&, void*) = nullptr;  // 派发热路径:一次间接调用
    void* Userdata    = nullptr;
    void (*DeleteUser)(void*) = nullptr;        // thunk 用户数据析构(自由函数为 nullptr)
    uint32_t TimesRemaining = 0;                // 限次订阅剩余次数(0 = 无限;
                                                // subscribeOnce = 1,subscribeFor = N)
    bool   IsTombstone = false;                 // 派发中退订:只打标,flush 末尾清扫
};

struct TypeSlot {
    uint32_t Head = EmptyNodeIndex;
    uint32_t Tail = EmptyNodeIndex;
};

} // namespace infra

#endif // PICTOR_EVENT_HPP
