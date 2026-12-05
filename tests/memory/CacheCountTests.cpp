#include "TestFramework.h"
#include <infra/memory/detail/ThreadCache.hpp>

#include <limits>
#include <memory>
#include <vector>

PICTOR_TEST_CASE(MemoryFreeListCountAcrossUint16Limit)
{
    constexpr auto limit = std::numeric_limits<uint16_t>::max();
    std::vector<void*> nodes(size_t{limit} + 1);
    pictor::infra::impl::FreeList list;
    for (auto& node : nodes) list.push(&node);
    PICTOR_CHECK_EQ(list.getCount(), nodes.size());

    void* tail = nullptr;
    void* head = list.popBatch(limit, tail);
    PICTOR_CHECK_EQ(list.getCount(), size_t{1});
    list.pushBatch(head, tail, limit);
    PICTOR_CHECK_EQ(list.getCount(), nodes.size());
    for (auto node = nodes.rbegin(); node != nodes.rend(); ++node) {
        PICTOR_CHECK(list.pop() == &*node);
    }
    PICTOR_CHECK_EQ(list.getCount(), size_t{0});
}

PICTOR_TEST_CASE(MemoryThreadCacheLargeDeferredRefillAndFlush)
{
    using namespace pictor::infra::impl;
    constexpr auto limit = std::numeric_limits<uint16_t>::max();
    pictor::infra::AllocatorConfig config;
    config.ThreadCacheMaxPerClass = limit;
    config.RefillBatchSize = limit;
    config.ThreadCacheMaxBytes = 128u * 1024u * 1024u;
    auto pages = std::make_unique<PageAllocator>(config);
    auto pool = std::make_unique<CentralPool>(*pages);
    ThreadCache cache(*pool, config);
    const auto sizeClass = sizeToClassIndex(16);
    const auto blockSize = classIndexToSize(sizeClass);
    std::vector<void*> blocks(2 * (size_t{limit} + 1));

    for (bool idle : {false, true}) {
        for (auto& block : blocks) {
            block = cache.allocate(sizeClass, blockSize).Block;
            if (!block) {
                PICTOR_CHECK(block != nullptr);
                return;
            }
        }
        for (auto block : blocks) cache.deallocate(sizeClass, blockSize, block);
        auto deferred = cache.getDeferredBytes();
        PICTOR_CHECK(deferred > size_t{limit} * blockSize);
        PICTOR_CHECK(cache.getCurrentBytes() <= size_t{limit} * blockSize);
        PICTOR_CHECK_EQ(cache.getCurrentBytes() + deferred, blocks.size() * blockSize);

        const auto localCount = cache.getCurrentBytes() / blockSize;
        if (localCount >= blocks.size()) {
            PICTOR_CHECK(localCount < blocks.size());
            return;
        }
        for (size_t index = 0; index <= localCount; ++index) {
            auto allocation = cache.allocate(sizeClass, blockSize);
            PICTOR_CHECK(allocation.Hit);
            blocks[index] = allocation.Block;
        }
        PICTOR_CHECK_EQ(deferred - cache.getDeferredBytes(), ThreadCacheDeferredDrainMaxBatch * blockSize);
        for (size_t index = 0; index <= localCount; ++index) {
            cache.deallocate(sizeClass, blockSize, blocks[index]);
        }
        if (idle) cache.onIdle();
        else cache.flushAll();
        PICTOR_CHECK_EQ(cache.getCurrentBytes(), size_t{0});
        PICTOR_CHECK_EQ(cache.getDeferredBytes(), size_t{0});
    }
}