#include "TestFramework.h"
#include "infra/memory/MemoryAllocator.hpp"

#include <chrono>
#include <future>
#include <limits>
#include <thread>

namespace
{
    using namespace pictor::infra;

    struct CountingObserver
    {
        int Calls = 0;
        void onMemoryEvent(const MemoryEvent&) { ++Calls; }
    };

    struct DisablingObserver
    {
        MemoryEventBus& Bus;
        CountingObserver& Next;
        int Calls = 0;
        bool SelfDrained = true;
        bool NextDrained = false;

        void onMemoryEvent(const MemoryEvent&)
        {
            ++Calls;
            SelfDrained = Bus.unbind(*this);
            NextDrained = Bus.unbind(Next);
        }
    };

    struct DispatchResult
    {
        int FirstCalls, DisabledCalls, RemainingCalls;
        bool SelfDrained, NextDrained, ExternalDrain, Empty;
    };

    PICTOR_TEST_CASE(MemoryContractDisabledObserverSnapshot)
    {
        std::packaged_task<DispatchResult()> Dispatch([] {
            MemoryEventBus Bus;
            CountingObserver Next, Remaining;
            DisablingObserver First{Bus, Next};
            Bus.bind(First);
            Bus.bind(Next);
            Bus.bind(Remaining);
            Bus.emit(MemoryEvent{});
            Bus.emit(MemoryEvent{});
            const bool Drained = Bus.unbind(First) && Bus.unbind(Next) && Bus.unbind(Remaining);
            return DispatchResult{First.Calls, Next.Calls, Remaining.Calls, First.SelfDrained,
                                  First.NextDrained, Drained, !Bus.hasObservers()};
        });
        auto Result = Dispatch.get_future();
        std::thread Worker(std::move(Dispatch));
        const bool Ready = Result.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        if (Ready) Worker.join();
        else Worker.detach();
        PICTOR_CHECK(Ready);
        if (!Ready) return;
        const auto Outcome = Result.get();
        PICTOR_CHECK_EQ(Outcome.FirstCalls, 1);
        PICTOR_CHECK_EQ(Outcome.DisabledCalls, 0);
        PICTOR_CHECK_EQ(Outcome.RemainingCalls, 2);
        PICTOR_CHECK(!Outcome.SelfDrained);
        PICTOR_CHECK(Outcome.NextDrained);
        PICTOR_CHECK(Outcome.ExternalDrain);
        PICTOR_CHECK(Outcome.Empty);
    }

    PICTOR_TEST_CASE(MemoryContractObservedShrinkAndUnsizedFree)
    {
        MemoryStatisticsObserver Stats;
        AllocatorFacade::bindObserver(Stats);
        const auto Baseline = Stats.getSnapshot().CurrentBytes;
        void* Neighbor = AllocatorFacade::allocateNoThrow(77, 16);
        void* Original = AllocatorFacade::allocateNoThrow(31, 16);
        const bool Allocated = Neighbor && Original;
        const auto Before = Stats.getSnapshot().CurrentBytes;
        void* Smaller = Original ? AllocatorFacade::reallocate(Original, 31, 29, 16, 0, true) : nullptr;
        const auto AfterShrink = Stats.getSnapshot().CurrentBytes;
        const bool AllocationsSucceeded = Allocated && Smaller;
        AllocatorFacade::deallocateUnknown(Smaller ? Smaller : Original);
        const auto AfterFree = Stats.getSnapshot().CurrentBytes;
        AllocatorFacade::deallocateUnknown(Neighbor);
        const auto End = Stats.getSnapshot().CurrentBytes;
        PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
        PICTOR_CHECK(AllocationsSucceeded);
        PICTOR_CHECK_EQ(Before, Baseline + 77 + 31);
        PICTOR_CHECK_EQ(AfterShrink, Baseline + 77 + 29);
        PICTOR_CHECK_EQ(AfterFree, Baseline + 77);
        PICTOR_CHECK_EQ(End, Baseline);
    }

    PICTOR_TEST_CASE(MemoryContractConfigureRejections)
    {
        AllocatorConfig Invalid;
        Invalid.RefillBatchSize = 0;
        PICTOR_CHECK(!AllocatorFacade::configure(Invalid));
        const auto& Engine = impl::MemoryAllocatorEngine::self();
        const auto Original = Engine.getConfig().RefillBatchSize;
        PICTOR_CHECK_NE(Original, 0);
        auto Late = Engine.getConfig();
        Late.RefillBatchSize = Original == 1 ? 2 : 1;
        PICTOR_CHECK(!AllocatorFacade::configure(Late));
        PICTOR_CHECK_EQ(Engine.getConfig().RefillBatchSize, Original);
    }

#if INFRA_MEM_ENABLE_DEBUG_GUARDS && INFRA_MEM_ENABLE_UAF_DETECTION
    PICTOR_TEST_CASE(MemoryContractGuardedUnsizedFreeUsesQuarantine)
    {
        auto& Engine = impl::MemoryAllocatorEngine::self();
        struct DiagnosticObserver
        {
            unsigned Issues = 0;
            void onMemoryEvent(const MemoryEvent& Event)
            {
                if (Event.Type == MemoryEventType::GuardCorruption ||
                    Event.Type == MemoryEventType::UseAfterFree ||
                    Event.Type == MemoryEventType::DoubleFree) ++Issues;
            }
        } Diagnostics;
        AllocatorFacade::bindObserver(Diagnostics);
        void* Block = AllocatorFacade::allocateNoThrow(37, 16);
        const bool Allocated = Block != nullptr;
        AllocatorFacade::flushDeferredFrees();
        const auto Before = Engine.getRuntimeStats();
        AllocatorFacade::deallocateUnknown(Block);
        const auto Queued = Engine.getRuntimeStats();
        AllocatorFacade::flushDeferredFrees();
        const auto Drained = Engine.getRuntimeStats();
        PICTOR_CHECK(AllocatorFacade::unbindObserver(Diagnostics));
        PICTOR_CHECK(Allocated);
        PICTOR_CHECK_EQ(Queued.QuarantineEntryCount, Before.QuarantineEntryCount + 1);
        PICTOR_CHECK_GT(Queued.QuarantineBytes, Before.QuarantineBytes);
        PICTOR_CHECK_EQ(Drained.QuarantineEntryCount, Before.QuarantineEntryCount);
        PICTOR_CHECK_EQ(Drained.QuarantineBytes, Before.QuarantineBytes);
        PICTOR_CHECK_EQ(Diagnostics.Issues, 0u);
    }
#endif

    PICTOR_TEST_CASE(MemoryContractVirtualRangesAndAccounting)
    {
        using VM = impl::VirtualMemory;
        const auto Page = VM::getSystemPageSize();
        const auto Before = VM::getStatistics();
        auto Region = VM::reserve(3 * Page, false);
        if (!Region.isValid()) { PICTOR_CHECK(Region.isValid()); return; }
        const auto Bytes = Region.ReservedSize;
        const bool Whole = VM::commit(Region, 0, Bytes);
        if (!Whole) { VM::release(Region); PICTOR_CHECK(Whole); return; }
        Region.Base[Page - 1] = std::byte{0x35};
        Region.Base[2 * Page] = std::byte{0x53};
        const auto Committed = VM::getStatistics();
        constexpr auto Max = std::numeric_limits<std::size_t>::max();
        bool AllRejected = true;
        for (const auto& [Offset, Length] : {std::pair<std::size_t, std::size_t>{1, Page},
                                            {0, 0}, {Bytes, 1}, {Page, Max}})
        {
            AllRejected &= !VM::commit(Region, Offset, Length);
            AllRejected &= !VM::decommit(Region, Offset, Length);
        }
        const auto Rejected = VM::getStatistics();
        const auto KnownAfterRejections = Region.CommittedSize.load();
        const bool Removed = AllRejected && VM::decommit(Region, Page, 1);
        const auto KnownAfterDecommit = Region.CommittedSize.load();
        const bool Restored = Removed && VM::commit(Region, Page, 1);
        const bool NeighborsIntact = Restored && Region.Base[Page - 1] == std::byte{0x35}
                                              && Region.Base[2 * Page] == std::byte{0x53};
        VM::release(Region);
        const auto End = VM::getStatistics();
        PICTOR_CHECK(AllRejected);
        PICTOR_CHECK_EQ(KnownAfterRejections, Bytes);
        PICTOR_CHECK_EQ(Rejected.Commit.Count, Committed.Commit.Count);
        PICTOR_CHECK_EQ(Rejected.Commit.Bytes, Committed.Commit.Bytes);
        PICTOR_CHECK_EQ(Rejected.Decommit.Count, Committed.Decommit.Count);
        PICTOR_CHECK_EQ(Rejected.Decommit.Bytes, Committed.Decommit.Bytes);
        PICTOR_CHECK(Removed);
        PICTOR_CHECK_EQ(KnownAfterDecommit, 0u);
        PICTOR_CHECK(Restored);
        PICTOR_CHECK(NeighborsIntact);
        PICTOR_CHECK(!Region.isValid());
        PICTOR_CHECK_EQ(End.Reserve.Count, Before.Reserve.Count + 1);
        PICTOR_CHECK_EQ(End.Reserve.Bytes, Before.Reserve.Bytes + Bytes);
        PICTOR_CHECK_EQ(End.Commit.Count, Before.Commit.Count + 2);
        PICTOR_CHECK_EQ(End.Commit.Bytes, Before.Commit.Bytes + Bytes + Page);
        PICTOR_CHECK_EQ(End.Decommit.Count, Before.Decommit.Count + 1);
        PICTOR_CHECK_EQ(End.Decommit.Bytes, Before.Decommit.Bytes + Page);
        PICTOR_CHECK_EQ(End.Release.Count, Before.Release.Count + 1);
        PICTOR_CHECK_EQ(End.Release.Bytes, Before.Release.Bytes + Bytes);
        PICTOR_CHECK_EQ(Committed.LiveReservedBytes, Before.LiveReservedBytes + Bytes);
        PICTOR_CHECK_EQ(End.LiveReservedBytes, Before.LiveReservedBytes);
    }
}