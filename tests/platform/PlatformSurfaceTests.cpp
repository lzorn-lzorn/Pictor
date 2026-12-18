// PlatformSurfaceTests.cpp — 呈现面管理器单元测试(Mock 后端 + 假 Provider).
//
// 覆盖: 提供者注册/创建(含尺寸跟随窗口)/原生句柄交接/resize/present/
//       呈现模式更新/销毁/句柄失效/无提供者错误路径.

#include "TestFramework.h"

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/backends/MockBackend.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

/// @brief 记录调用轨迹的假呈现面提供者.
struct FakeSurfaceProvider final : public infra::ISurfaceProvider {
    int CreateCalls{0};
    int DestroyCalls{0};
    int PresentCalls{0};
    int ResizeCalls{0};

    infra::NativeWindowHandle LastHandle;
    infra::SurfaceDescriptor  LastDesc;
    uint32_t LastResizeWidth{0};
    uint32_t LastResizeHeight{0};

    void *createSwapchain(infra::NativeWindowHandle const& Handle,
                          infra::SurfaceDescriptor const& Desc) override {
        ++CreateCalls;
        LastHandle = Handle;
        LastDesc   = Desc;
        return reinterpret_cast<void *>(static_cast<uintptr_t>(0x1000 + CreateCalls));
    }

    void destroySwapchain(void *Swapchain) noexcept override {
        (void)Swapchain;
        ++DestroyCalls;
    }

    bool presentSwapchain(void *Swapchain) noexcept override {
        (void)Swapchain;
        ++PresentCalls;
        return true;
    }

    void resizeSwapchain(void *Swapchain, uint32_t Width, uint32_t Height) noexcept override {
        (void)Swapchain;
        ++ResizeCalls;
        LastResizeWidth  = Width;
        LastResizeHeight = Height;
    }
};

[[nodiscard]] bool initApp(infra::GenericApplication &App,
                           infra::ISurfaceProvider *Provider) {
    infra::AppInitDescriptor Desc;
    Desc.Backend         = infra::platform::createMockBackend();
    Desc.SurfaceProvider = Provider;
    return App.initialize(std::move(Desc));
}

} // namespace

PICTOR_TEST_CASE(PlatformSurfaceCreateAndHandoff) {
    infra::GenericApplication App;
    FakeSurfaceProvider Provider;
    PICTOR_CHECK(initApp(App, &Provider));
    auto &Windows  = App.getWindowManager();
    auto &Surfaces = App.getSurfaceManager();

    infra::WindowDescriptor WindowDesc;
    WindowDesc.Bounds = infra::Rectangle{0, 0, 1280, 720};
    infra::WindowRef const Window = Windows.createWindow(WindowDesc);
    PICTOR_CHECK_NE(Window, infra::InvalidWindow);

    // 尺寸 0 → 跟随窗口像素尺寸
    infra::SurfaceDescriptor Desc;
    Desc.Window = Window;
    infra::SurfaceRef const Surface = Surfaces.createSurface(Desc);
    PICTOR_CHECK_NE(Surface, infra::InvalidSurface);
    PICTOR_CHECK_EQ(Provider.CreateCalls, 1);
    PICTOR_CHECK_EQ(Provider.LastDesc.Window, Window);
    PICTOR_CHECK_EQ(Provider.LastDesc.Width, uint32_t{1280});
    PICTOR_CHECK_EQ(Provider.LastDesc.Height, uint32_t{720});
    PICTOR_CHECK_EQ(Provider.LastHandle.Backend, infra::EBackendKind::Mock);

    infra::SurfaceInfo const Info = Surfaces.getSurfaceInfo(Surface);
    PICTOR_CHECK_EQ(Info.Window, Window);
    PICTOR_CHECK_EQ(Info.Width, uint32_t{1280});
    PICTOR_CHECK_EQ(Info.Height, uint32_t{720});
    PICTOR_CHECK_EQ(Info.Present, infra::EPresentMode::Fifo);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformSurfaceResizePresentAndMode) {
    infra::GenericApplication App;
    FakeSurfaceProvider Provider;
    PICTOR_CHECK(initApp(App, &Provider));
    auto &Windows  = App.getWindowManager();
    auto &Surfaces = App.getSurfaceManager();

    infra::WindowDescriptor WindowDesc;
    WindowDesc.Bounds = infra::Rectangle{0, 0, 640, 480};
    infra::SurfaceDescriptor Desc;
    Desc.Window = Windows.createWindow(WindowDesc);

    infra::SurfaceRef const Surface = Surfaces.createSurface(Desc);
    PICTOR_CHECK_NE(Surface, infra::InvalidSurface);

    PICTOR_CHECK(Surfaces.resizeSurface(Surface, 1920, 1080));
    PICTOR_CHECK_EQ(Provider.ResizeCalls, 1);
    PICTOR_CHECK_EQ(Provider.LastResizeWidth, uint32_t{1920});
    PICTOR_CHECK_EQ(Provider.LastResizeHeight, uint32_t{1080});
    PICTOR_CHECK_EQ(Surfaces.getSurfaceInfo(Surface).Width, uint32_t{1920});

    PICTOR_CHECK(Surfaces.presentSurface(Surface));
    PICTOR_CHECK_EQ(Provider.PresentCalls, 1);

    PICTOR_CHECK(Surfaces.setPresentMode(Surface, infra::EPresentMode::Immediate));
    PICTOR_CHECK_EQ(Surfaces.getSurfaceInfo(Surface).Present, infra::EPresentMode::Immediate);

    // 非法尺寸
    PICTOR_CHECK(!Surfaces.resizeSurface(Surface, 0, 1080));
    PICTOR_CHECK_EQ(Surfaces.lastError().Code, infra::EStatus::InvalidArgument);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformSurfaceDestroyAndStaleHandle) {
    infra::GenericApplication App;
    FakeSurfaceProvider Provider;
    PICTOR_CHECK(initApp(App, &Provider));
    auto &Windows  = App.getWindowManager();
    auto &Surfaces = App.getSurfaceManager();

    infra::WindowDescriptor WindowDesc;
    WindowDesc.Bounds = infra::Rectangle{0, 0, 320, 240};
    infra::SurfaceDescriptor Desc;
    Desc.Window = Windows.createWindow(WindowDesc);

    infra::SurfaceRef const Surface = Surfaces.createSurface(Desc);
    PICTOR_CHECK(Surfaces.destroySurface(Surface));
    PICTOR_CHECK_EQ(Provider.DestroyCalls, 1);

    PICTOR_CHECK(!Surfaces.presentSurface(Surface));
    PICTOR_CHECK_EQ(Surfaces.lastError().Code, infra::EStatus::InvalidHandle);
    PICTOR_CHECK_EQ(Surfaces.getSurfaceInfo(Surface).Width, uint32_t{0});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformSurfaceErrorPaths) {
    infra::GenericApplication App;
    // 未注册 Provider
    infra::AppInitDescriptor Desc;
    Desc.Backend = infra::platform::createMockBackend();
    PICTOR_CHECK(App.initialize(std::move(Desc)));
    auto &Windows  = App.getWindowManager();
    auto &Surfaces = App.getSurfaceManager();

    infra::WindowDescriptor WindowDesc;
    WindowDesc.Bounds = infra::Rectangle{0, 0, 320, 240};
    infra::SurfaceDescriptor SurfaceDesc;
    SurfaceDesc.Window = Windows.createWindow(WindowDesc);

    PICTOR_CHECK_EQ(Surfaces.createSurface(SurfaceDesc), infra::InvalidSurface);
    PICTOR_CHECK_EQ(Surfaces.lastError().Code, infra::EStatus::Error);

    // 无效窗口句柄
    FakeSurfaceProvider Provider;
    Surfaces.setSurfaceProvider(&Provider);
    SurfaceDesc.Window = infra::InvalidWindow;
    PICTOR_CHECK_EQ(Surfaces.createSurface(SurfaceDesc), infra::InvalidSurface);
    PICTOR_CHECK_EQ(Surfaces.lastError().Code, infra::EStatus::InvalidHandle);
    App.shutdown();
}
