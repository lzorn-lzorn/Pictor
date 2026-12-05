#include "TestFramework.h"
#include <infra/memory/detail/CentralPool.hpp>
#include <infra/memory/detail/FreeList.hpp>

#include <array>
#include <atomic>
#include <latch>
#include <memory>
#include <thread>
#include <vector>

PICTOR_TEST_CASE(MemorySpanLifetimeMixedReturnAndConcurrentProbe)
{
    using namespace pictor::infra::impl;
    auto pages = std::make_unique<PageAllocator>(pictor::infra::AllocatorConfig{});
    auto pool = std::make_unique<CentralPool>(*pages);
    const auto sizeClass = sizeToClassIndex(MaxSmallAllocation);
    const auto info = pool->getSizeClassInfo(sizeClass);
    constexpr size_t spanCount = 10;
    std::array<std::vector<void*>, spanCount> spans;
    for (auto& blocks : spans) {
        blocks.resize(info.BlocksPerSpan);
    }

    auto fetch = [&](auto& blocks) {
        const auto count = pool->fetchBatch(sizeClass, blocks.data(), info.BlocksPerSpan);
        PICTOR_CHECK_EQ(count, info.BlocksPerSpan);
        return count == info.BlocksPerSpan;
    };
    auto returnMixed = [&](size_t firstSpan) {
        void* head = nullptr;
        uint32_t count = 0;
        for (size_t block = 0; block < info.BlocksPerSpan; ++block) {
            for (size_t span = firstSpan; span < spanCount; ++span) {
                // H2: 内嵌 next 指针经混淆写入(与分配器编码口径一致).
                *static_cast<void**>(spans[span][block]) =
                    obfuscateBlockLink(spans[span][block], head);
                head = spans[span][block];
                ++count;
            }
        }
        pool->returnBatch(sizeClass, head, count);
    };
    for (auto& blocks : spans) {
        if (!fetch(blocks)) return;
    }
    const auto held = static_cast<std::byte*>(spans.front().front());
    const auto observed = static_cast<std::byte*>(spans[2].front());
    std::atomic<bool> failed{false};
    std::latch started{1};
    std::jthread reader([&](std::stop_token stop) {
        do {
            const auto stable = pool->probeBlock(held + 1);
            const auto transient = pool->probeBlock(observed + 1);
            if (!stable.Valid || stable.RawPtr != held || stable.UserOffset != 1 ||
                (transient.Valid && (transient.RawPtr != observed || transient.SizeClassIndex != sizeClass ||
                                     transient.UserOffset != 1 || transient.BlockSize != info.BlockSize))) {
                failed.store(true);
            }
            if (!started.try_wait()) {
                started.count_down();
            }
        } while (!stop.stop_requested());
    });
    started.wait();
    for (size_t round = 0; round < 20; ++round) {
        auto& sibling = spans.front().back();
        *static_cast<void**>(sibling) = obfuscateBlockLink(sibling, nullptr);
        pool->returnBatch(sizeClass, sibling, 1);
        const auto fetched = pool->fetchBatch(sizeClass, &sibling, 1);
        PICTOR_CHECK_EQ(fetched, 1u);
        if (!fetched) return;
        returnMixed(1);
        if (round == 0) PICTOR_CHECK(!pool->probeBlock(observed).Valid);
        PICTOR_CHECK_EQ(pool->getPageToSpanPoolStats().SpanObjectsInUse, size_t{3});
        for (size_t span = 1; span < spanCount; ++span) {
            if (!fetch(spans[span])) return;
        }
    }
    reader.request_stop();
    reader.join();
    PICTOR_CHECK(!failed.load());
    returnMixed(0);
    PICTOR_CHECK_EQ(pool->getPageToSpanPoolStats().SpanObjectsInUse, size_t{2});
}