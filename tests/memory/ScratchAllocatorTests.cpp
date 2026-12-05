#include "TestFramework.h"
#include "infra/memory/ScratchAllocator.hpp"

#include <cstdint>
#include <cstring>

namespace
{
    using namespace pictor::infra;

    PICTOR_TEST_CASE(ScratchAllocatorBumpAndAlignment)
    {
        ScratchAllocator::onThreadExit();
        ScratchAllocator::beginFrame(1);

        void* A = ScratchAllocator::allocate(100);
        void* B = ScratchAllocator::allocate(100, 64);
        void* Z = ScratchAllocator::allocateZeroed(32);

        PICTOR_CHECK(A != nullptr);
        PICTOR_CHECK(B != nullptr);
        PICTOR_CHECK(Z != nullptr);
        PICTOR_CHECK_EQ(reinterpret_cast<std::uintptr_t>(B) % 64u, 0u);
        PICTOR_CHECK_EQ(*(static_cast<unsigned char*>(Z)), 0u);

        const ScratchStats Stats = ScratchAllocator::getStats();
        PICTOR_CHECK_GE(Stats.ActiveUsedBytes, 100u + 100u + 32u);

        ScratchAllocator::onThreadExit();
    }

    PICTOR_TEST_CASE(ScratchAllocatorNestedMarkRelease)
    {
        ScratchAllocator::onThreadExit();
        ScratchAllocator::beginFrame(1);

        const ScratchAllocator::Mark Outer = ScratchAllocator::mark();
        void* X = ScratchAllocator::allocate(64);
        PICTOR_CHECK(X != nullptr);

        const ScratchAllocator::Mark Inner = ScratchAllocator::mark();
        void* Y = ScratchAllocator::allocate(64);
        PICTOR_CHECK(Y != nullptr);

        ScratchAllocator::release(Inner); // 回卷内层

        void* Z = ScratchAllocator::allocate(64); // 复用 Y 之后的空间
        PICTOR_CHECK(Z != nullptr);

        ScratchAllocator::release(Outer); // 回卷外层

        void* W = ScratchAllocator::allocate(64);
        PICTOR_CHECK(W != nullptr);

        ScratchAllocator::onThreadExit();
    }

    PICTOR_TEST_CASE(ScratchAllocatorOverflowFallsBack)
    {
        ScratchAllocator::onThreadExit();
        ScratchAllocator::beginFrame(1);

        const size_t Big = 3u * 1024u * 1024u; // > 默认 MaxBumpAllocation(1MB)
        void* P = ScratchAllocator::allocate(Big);
        PICTOR_CHECK(P != nullptr);
        std::memset(P, 0xAB, Big);

        const ScratchStats Stats = ScratchAllocator::getStats();
        PICTOR_CHECK_GE(Stats.ActiveOverflowCount, 1u);
        PICTOR_CHECK_GE(Stats.ActiveOverflowBytes, Big);

        ScratchAllocator::onThreadExit();
    }

    PICTOR_TEST_CASE(ScratchAllocatorResetTargetsInactiveBuffer)
    {
        ScratchAllocator::onThreadExit();
        ScratchAllocator::beginFrame(1); // swap → active=1

        char* A = static_cast<char*>(ScratchAllocator::allocate(128));
        A[0] = 'A';

        ScratchAllocator::swap(); // active → 0

        char* B = static_cast<char*>(ScratchAllocator::allocate(128));
        B[0] = 'B';

        ScratchAllocator::reset(); // 回收非活跃缓冲(A 所在)

        PICTOR_CHECK_EQ(B[0], 'B'); // 活跃缓冲未被 reset 破坏

        ScratchAllocator::onThreadExit();
    }

    PICTOR_TEST_CASE(ScratchAllocatorTypedHelpers)
    {
        ScratchAllocator::onThreadExit();
        ScratchAllocator::beginFrame(2);

        struct Vec
        {
            float X, Y, Z;
        };

        Vec* V = ScratchAllocator::allocateObject<Vec>();
        V->X = 1.0f;
        V->Y = 2.0f;
        V->Z = 3.0f;

        Vec* Arr = ScratchAllocator::allocateArray<Vec>(4);
        for (int I = 0; I < 4; ++I)
        {
            Arr[I].X = static_cast<float>(I);
        }

        PICTOR_CHECK_NEAR(V->X, 1.0f, 1e-6);
        PICTOR_CHECK_NEAR(Arr[3].X, 3.0f, 1e-6);

        ScratchAllocator::onThreadExit();
    }
}
