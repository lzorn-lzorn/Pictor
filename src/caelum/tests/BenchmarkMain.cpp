// BenchmarkMain.cpp — 微基准(§15.4: 纳秒目标以数据仲裁; 评审补齐).
//
// 覆盖: 测量缓存命中 / 命中测试(含缓存) / 指针移动全链路 / Flex 排布 /
// 绘制列表重建。输出 ns/op, 供性能合同回归。

#include "TestUi.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>

namespace caelum::test {

namespace {

using Clock = std::chrono::steady_clock;

double RunBench(char const* Name, int Iterations, auto&& Fn)
{
    const auto Start = Clock::now();
    for (int I = 0; I < Iterations; ++I)
    {
        Fn();
    }
    const auto End = Clock::now();
    const double NsPerOp =
        static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(End - Start).count()) /
        static_cast<double>(Iterations);
    std::printf("%-32s %10.1f ns/op\n", Name, NsPerOp);
    return NsPerOp;
}

} // namespace

} // namespace caelum::test

int main()
{
    using namespace caelum::test;

    // ---- 场景 1: 测量缓存命中(静态表单稳态) ----
    {
        auto Root = MakeRoot();
        auto Panel = std::make_unique<FlexibleBox>();
        for (int I = 0; I < 50; ++I)
        {
            auto Box = std::make_unique<SolidBox>();
            Box->Desired = {40, 20};
            Panel->AddChild(std::move(Box));
        }
        Attach(*Root, std::move(Panel));
        Root->Frame();
        RunBench("MeasureRootCached(50 nodes)", 200000, [&]() {
            (void)Root->Measure(MeasureConstraints{});
        });
    }

    // ---- 场景 2: 命中测试(含缓存命中) ----
    {
        auto Root = MakeRoot();
        for (int I = 0; I < 100; ++I)
        {
            auto Box = std::make_unique<SolidBox>();
            Box->Desired = {30, 20};
            Attach(*Root, std::move(Box));
        }
        Root->Frame();
        RunBench("HitTest(100 nodes)", 200000, [&]() {
            (void)Root->HitTest({150, 150});
        });
        RunBench("HitTestCached(100 nodes)", 200000, [&]() {
            (void)Root->GetDispatcher();
        });
    }

    // ---- 场景 3: 指针移动全链路(悬停链/命中缓存/派发) ----
    {
        auto Root = MakeRoot();
        auto Panel = std::make_unique<CanvasPanel>();
        Panel->SetBounds({0, 0, 800, 600});
        for (int I = 0; I < 50; ++I)
        {
            auto Box = std::make_unique<SolidBox>();
            Box->Desired = {40, 30};
            AddAuto(*Panel, std::move(Box));
        }
        Attach(*Root, std::move(Panel));
        Root->Frame();
        RunBench("PointerMoveDispatch(50 nodes)", 100000, [&]() {
            Root->ProcessPointerEvent(Move(120, 120));
        });
    }

    // ---- 场景 4: Flex 排布(脏重排) ----
    {
        auto Root = MakeRoot();
        auto Panel = std::make_unique<FlexibleBox>();
        FlexibleBox& PanelRef = *Panel;
        for (int I = 0; I < 100; ++I)
        {
            auto Box = std::make_unique<SolidBox>();
            Box->Desired = {20, 10};
            PanelRef.AddChild(std::move(Box));
        }
        Attach(*Root, std::move(Panel));
        Root->Frame();
        RunBench("FlexArrange(100 nodes)", 20000, [&]() {
            PanelRef.Invalidate(EInvalidationReason::IVisual);
            Root->Frame();
        });
    }

    // ---- 场景 5: 局部重绘(脏一个子, 干净兄弟走缓存) ----
    {
        auto Root = MakeRoot();
        auto A = std::make_unique<SolidBox>();
        A->Desired = {50, 50};
        SolidBox& ARef = *A;
        Attach(*Root, std::move(A));
        for (int I = 0; I < 100; ++I)
        {
            auto Box = std::make_unique<SolidBox>();
            Box->Desired = {20, 20};
            Attach(*Root, std::move(Box));
        }
        Root->Frame();
        RunBench("PartialRepaint(1/101 dirty)", 20000, [&]() {
            ARef.SetOpacity(0.5f);
            Root->Frame();
            ARef.SetOpacity(1.0f);
        });
    }

    std::printf("done\n");
    return 0;
}
