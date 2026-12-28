// EventBus.cpp — 总线核心非模板实现: 构造 / 析构 / 派发 / flush / 退订 / 内省。
//
// Created by Lzorn on 2026/12/28.

#include "EventBus.hpp"

namespace infra::eventbus {

Bus::Bus(std::string_view InTag, BusOptions const& Options)
    : OwnerThreadId(std::this_thread::get_id()),   // 线程契约自此生效
      Tag(InTag),
      ThreadSafe(Options.ThreadSafe) {
    Slots.reserve(Options.TypeCapacity);
    Deferred.init(nextPow2(Options.DeferredCapacity));
    if (ThreadSafe) {
        InboxStore = makeAllocated<RealInbox>();
    }
}

Bus::~Bus() {
    // 契约: 全部句柄应先于总线析构; 以下为兜底清理。
    // ① 残余回调(含堆 thunk 归还)② 延迟环残留 ③ inbox 残留 ④ 环缓冲释放。
    for (auto const& Slot : Slots) {
        if (Slot == nullptr) {
            continue;
        }
        while (Slot->Calls.Head != EmptyNodeIndex) {
            unlinkAndFree(Slot->Calls.Head, *NodePool.getIterator(Slot->Calls.Head));
        }
    }
    while (Deferred.Head != Deferred.Tail) {
        release(Deferred.slot(Deferred.Head++));
    }
    if (InboxStore) {
        while (auto Popped = InboxStore->tryPop()) {
            release(*Popped);
        }
    }
    Deferred.deinit();
}

uint32_t Bus::doFlush() {
    checkOwnerThread();
    assert(DispatchDepth == 0 && "EventBus::flush: 不应在派发回调中调用");
    Deferred.Watermark = Deferred.Tail;
    uint32_t Dispatched = 0;

    DispatchScope Scope(DispatchDepth);   // 排空期间退订走墓碑路径,末尾统一清扫
    EventPacket Batch[64];
    PICTOR_TRY {
        // 顺序契约: inbox(跨线程)先于延迟环(本线程),各自 FIFO;seq 单调递增。
        if (InboxStore) {
            for (size_t Count = InboxStore->tryPopBulk(Batch, 64); Count > 0;
                 Count = InboxStore->tryPopBulk(Batch, 64)) {
                for (size_t I = 0; I < Count; ++I) {
                    Batch[I].Seq = ++Seq;
                    dispatchNow(Batch[I]);
                    ++Dispatched;
                }
            }
        }
        while (Deferred.Head != Deferred.Watermark) {
            // 先把事件包整体移出环再派发: 回调内重入 emitDeferred 复用同槽
            // 也不会覆盖正在派发的负载(负载已在本函数栈上); 移出后槽内仅剩
            // 可析构残留(内联)或空槽(池化), 下次写入前由 constructPayload 清理。
            EventPacket Pkt = std::move(Deferred.slot(Deferred.Head++));
            Pkt.Seq = ++Seq;
            dispatchNow(Pkt);
            ++Dispatched;
        }
    }
    PICTOR_CATCH_ALL {
        // 回调抛出: 当前批次中尚未派发的包统一归还(已释放的包钩子已清空,
        // 重复释放为安全空操作); 延迟环中未取出的槽不受影响, 下一轮继续。
        for (EventPacket& P : Batch) {
            release(P);
        }
        PICTOR_RETHROW;
    }

    sweepTombstones();
    Stats.Dispatched += Dispatched;
    return Dispatched;
}

void Bus::doUnsubscribe(uint32_t Node, uint32_t Generation) {
    checkOwnerThread();
    if (Node >= Generations.size() || Generations[Node] != Generation) {
        return;   // 已退订 / 槽位已被回收复用(防 ABA)
    }
    auto It = NodePool.getIterator(Node);
    if (DispatchDepth > 0) {
        It->IsTombstone = true;   // 派发中:只打标
        return;
    }
    unlinkAndFree(Node, *It);   // 快路径:立即摘除回收
}

bool Bus::doCheckPublisherRole(uint32_t TypeIndex, uint32_t ModuleIndex) const {
    return TypeIndex < Slots.size() && Slots[TypeIndex] != nullptr &&
           Slots[TypeIndex]->Publishers.contains(ModuleIndex);
}

uint32_t Bus::doCountLiveCallbacks(uint32_t TypeIndex) {
    if (TypeIndex >= Slots.size() || Slots[TypeIndex] == nullptr) {
        return 0;
    }
    uint32_t Count = 0;
    uint32_t Node = Slots[TypeIndex]->Calls.Head;
    while (Node != EmptyNodeIndex) {
        auto It = NodePool.getIterator(Node);
        if (!It->IsTombstone) {
            ++Count;
        }
        Node = It->Next;
    }
    return Count;
}

void Bus::doCollectDebugEntries(std::vector<RawEventEntry, EngineAllocator<RawEventEntry>>& Out) {
    for (uint32_t I = 0; I < Slots.size(); ++I) {
        if (Slots[I] == nullptr) {
            continue;
        }
        RawEventEntry Entry;
        Entry.EventName = EventTypeRegistry::instance().nameOf(I);
        RoleSet const& Publishers = Slots[I]->Publishers;
        RoleSet const& Listeners  = Slots[I]->Listeners;
        for (uint32_t K = 0; K < Publishers.size(); ++K) {
            Entry.PublisherIndices.push_back(Publishers.data()[K]);
        }
        for (uint32_t K = 0; K < Listeners.size(); ++K) {
            Entry.ListenerIndices.push_back(Listeners.data()[K]);
        }
        Entry.CallbackCount  = doCountLiveCallbacks(I);
        Entry.PoolSlotsInUse = Slots[I]->Pool.allocated();
        Out.push_back(std::move(Entry));
    }
}

void Bus::unsubscribeTrampoline(void* BusPtr, uint32_t Node, uint32_t Generation) {
    static_cast<Bus*>(BusPtr)->doUnsubscribe(Node, Generation);
}

// ---- 扇出:单次间接调用,零分配、零锁、零注册表访问 ----
void Bus::dispatchNow(EventPacket& Pkt) {
    ensureSlotCapacity(Pkt.TypeIndex);
    EventSlot* Slot = Pkt.TypeIndex < Slots.size() ? Slots[Pkt.TypeIndex].get() : nullptr;
    if (Slot == nullptr) {
        release(Pkt);   // 未声明类型: 兜底丢弃(Release;Debug 由 pushInbox/emit 断言)
        return;
    }
    dispatchNow(*Slot, Pkt);
}

void Bus::dispatchNow(EventSlot& Slot, EventPacket& Pkt) {
    PICTOR_TRY {
        uint32_t Node = Slot.Calls.Head;
        while (Node != EmptyNodeIndex) {
            auto It = NodePool.getIterator(Node);
            uint32_t const Next = It->Next;
            if (!It->IsTombstone) {
                // 限次订阅: 先扣减/打墓碑、再调用回调 —— 回调内重入同类型
                // 事件不再命中本节点(subscribeOnce 恰被调用一次); 本节点即将
                // 被调用, 计数语义与"实际被调用才计数"一致(被 Consumed 截断
                // 的后继节点根本不会走到这里)。
                uint32_t const Remaining = It->TimesRemaining;
                if (Remaining == 1) {
                    It->IsTombstone = true;   // 派发中: 打标, flush 末尾清扫
                } else if (Remaining != 0) {
                    It->TimesRemaining = Remaining - 1;
                }
                It->Fn(Pkt, It->Userdata);
                if ((Pkt.Flags & ConsumedFlag) != 0) {
                    break;   // 可中断事件: 已被消费, 停止扇出
                }
            }
            Node = Next;
        }
    }
    PICTOR_CATCH_ALL {
        release(Pkt);   // 回调抛出: 先归还负载再重抛, 不泄漏、不破坏后续 flush
        PICTOR_RETHROW;
    }
    release(Pkt);   // 负载析构 + 池槽位归还(平凡类型为 no-op)
}

void Bus::sweepTombstones() {
    for (auto const& Slot : Slots) {
        if (Slot == nullptr || Slot->Calls.Head == EmptyNodeIndex) {
            continue;
        }
        uint32_t Node = Slot->Calls.Head;
        while (Node != EmptyNodeIndex) {
            auto It = NodePool.getIterator(Node);
            uint32_t const Next = It->Next;
            if (It->IsTombstone) {
                unlinkAndFree(Node, *It);
            }
            Node = Next;
        }
    }
}

void Bus::unlinkAndFree(uint32_t Node, SubscriptNode& NodeRef) {
    TypeSlot& Slot = Slots[NodeRef.TypeIndex]->Calls;
    if (NodeRef.Prev != EmptyNodeIndex) {
        NodePool.getIterator(NodeRef.Prev)->Next = NodeRef.Next;
    } else {
        Slot.Head = NodeRef.Next;
    }
    if (NodeRef.Next != EmptyNodeIndex) {
        NodePool.getIterator(NodeRef.Next)->Prev = NodeRef.Prev;
    } else {
        Slot.Tail = NodeRef.Prev;
    }
    if (NodeRef.DeleteUser) {
        NodeRef.DeleteUser(NodeRef.Userdata);
    }
    ++Generations[Node];
    NodePool.erase(NodePool.getIterator(Node));
    ++Stats.SweptNodes;
}

void Bus::appendToList(TypeSlot& Slot, uint32_t Node) {
    if (Slot.Tail == EmptyNodeIndex) {
        Slot.Head = Slot.Tail = Node;
        return;
    }
    NodePool.getIterator(Slot.Tail)->Next = Node;
    NodePool.getIterator(Node)->Prev = Slot.Tail;
    Slot.Tail = Node;
}

void Bus::release(EventPacket& Pkt) {
    const bool WasPooled = (Pkt.Flags & PooledFlag) != 0;
    uint32_t const SlotIndex = WasPooled ? Pkt.pooledSlot() : 0;
    uint32_t const TypeIndex = Pkt.TypeIndex;
    Pkt.destroySelf();
    if (WasPooled) {
        if (TypeIndex < Slots.size() && Slots[TypeIndex] != nullptr) {
            Slots[TypeIndex]->Pool.free(SlotIndex);
        }
    }
}

} // namespace infra::eventbus
