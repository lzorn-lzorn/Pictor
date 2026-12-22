// ============================================================================
// OfflineDemo.cpp — mirfak 离线渲染演示(headless → PPM)
// ============================================================================
//
// 无窗口渲染一条完整管线: RHI headless 设备 → 网格注册 → 场景提交 →
// SceneRenderGraph(RDG: 阴影 + GPU 剔除 + 聚类 + 几何 + 调试线 + UI)→ 读回 →
// PPM 输出。同时作为端到端冒烟验证: 检查输出像素确实偏离清屏色(证明 GPU
// 真的画了)。
//
// 用法: MirfakOfflineDemo [输出.ppm] [--shadow] [--bloom] [--lights N]
//   --shadow  主方向光启用投影(1 级联阴影图)
//   --bloom   启用 Bloom 后处理(强度 0.6)
//   --lights N 在场景中加 N 盏点光(围绕立方体半径 2m 分布, 不同颜色;
//              验证 B2 前向+聚类路径 —— 点光可见、画面更亮)

#include <mirfak/Mirfak.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace {

using namespace pictor::mirfak;

bool RunDemo(std::string const& OutputPath, bool EnableShadow, bool EnableBloom, int ExtraPointLights)
{
    offline::OfflineSettings Settings;
    Settings.Width = 640;
    Settings.Height = 480;
    Settings.Format = pictor::rhi::EFormat::RGBA8_UNorm;
    Settings.Render.Post.Bloom = EnableBloom;
    if (EnableBloom) {
        Settings.Render.Post.BloomStrength = 0.6f;
    }

    offline::OfflineSession Session;
    std::fprintf(stderr, "[offline] 初始化会话...\n");
    if (!Session.initialize(Settings)) {
        std::fprintf(stderr, "[offline] 会话初始化失败(无 Vulkan 运行时/MoltenVK?)\n");
        return false;
    }
    std::printf("[offline] headless 设备就绪(%ux%u)\n", Session.width(), Session.height());

    // ① 网格: 旋转立方体 + 地面
    auto& Backend = Session.backend();
    scene::MeshHandle const Cube = Backend.meshes().registerMesh(scene::makeCube(0.6f));
    scene::MeshHandle const Plane = Backend.meshes().registerMesh(scene::makePlane(4.0f));
    if (!Cube.isValid() || !Plane.isValid()) {
        std::fprintf(stderr, "[offline] 网格注册失败\n");
        Session.shutdown();
        return false;
    }

    // ② 场景: 立方体(绕 Y 旋转 30°) + 地面 + 主光 + 相机
    scene::Scene Scene;
    Scene.Meshes.push_back(scene::MeshComponent{
        .Mesh = Cube,
        .LocalToWorld = { .Position = { 0.0f, 0.6f, 0.0f },
                          .Rotation = infra::Quaternion::fromAxisAngle({ 0, 1, 0 }, 0.6f) },
        .BaseColor = { 0.85f, 0.45f, 0.25f, 1.0f },
        .VisibilityMask = 0xFFFF,
        .CastShadow = true,
    });
    Scene.Meshes.push_back(scene::MeshComponent{
        .Mesh = Plane,
        .LocalToWorld = {},
        .BaseColor = { 0.35f, 0.38f, 0.45f, 1.0f },
        .VisibilityMask = 0xFFFF,
        .CastShadow = true,
    });
    Scene.Lights.push_back(scene::LightComponent{
        .Type = scene::ELightType::Directional,
        .Color = { 1.0f, 1.0f, 1.0f },
        .Intensity = 3.0f,
        .Range = 100.0f,
        .InnerCone = 0.8f,
        .OuterCone = 0.9f,
        .Position = { 0.0f, 0.0f, 0.0f },
        .Direction = { 0.5f, 0.9f, 0.35f },
        .SourceRadius = 0.05f,
        .CastShadow = EnableShadow,
        .Shadow = {},
    });

    // ②b B2 聚类验证: --lights N 添加 N 盏点光(围绕立方体半径 2m 均匀分布,
    //     不同颜色, 1/d² 衰减)。方向光之外的能量全部来自 cluster 列表路径。
    constexpr float TwoPi = 6.28318530718f;
    for (int I = 0; I < ExtraPointLights; ++I) {
        float const Angle = TwoPi * static_cast<float>(I) / static_cast<float>(ExtraPointLights);
        float const Hue = static_cast<float>(I) / static_cast<float>(ExtraPointLights);
        scene::LightComponent Light;
        Light.Type = scene::ELightType::Point;
        Light.Position = { std::cos(Angle) * 2.0f, 0.7f + 0.4f * std::sin(Angle * 3.0f),
                           std::sin(Angle) * 2.0f };
        Light.Color = { 0.5f + 0.5f * std::cos(TwoPi * Hue),
                        0.5f + 0.5f * std::cos(TwoPi * (Hue + 1.0f / 3.0f)),
                        0.5f + 0.5f * std::cos(TwoPi * (Hue + 2.0f / 3.0f)) };
        Light.Intensity = 10.0f;
        Light.Range = 6.0f;
        Light.CastShadow = false;
        Scene.Lights.push_back(Light);
    }
    if (ExtraPointLights > 0) {
        std::printf("[offline] 已添加 %d 盏点光(前向+聚类路径验证; 场景灯光总数 %zu)\n",
                    ExtraPointLights, Scene.Lights.size());
    }

    Scene.Camera.Position = { 0.0f, 2.2f, 4.5f };
    Scene.Camera.LookAt = { 0.0f, 0.8f, 0.0f };
    Scene.Sky.FallbackColor = { 0.10f, 0.15f, 0.25f };

    // ③ 调试线: 地面网格
    scene::DebugDrawList Debug;
    Debug.addGrid(4.0f, 1.0f, { 0.25f, 0.28f, 0.35f, 0.6f });

    // ④ UI 覆盖层(立即模式): 面板 + 滑条 + 进度条
    ui::ImmediateContext UI;
    UI.begin(static_cast<float>(Settings.Width), static_cast<float>(Settings.Height), {});
    {
        bool Open = true;
        if (UI.beginWindow("Mirfak Offline", { 20.0f, 20.0f, 240.0f, 130.0f }, &Open)) {
            float Speed = 1.0f;
            UI.slider({ 12.0f, 40.0f, 216.0f, 24.0f }, &Speed, 0.0f, 5.0f);
            UI.progressBar({ 12.0f, 78.0f, 216.0f, 14.0f }, 0.6f);
        }
        UI.endWindow();
    }
    UI.end();
    ui::UIDrawList const& UIList = UI.drawList();
    // ⑤ 渲染两帧(第二帧验证计划缓存与执行器复用); 调试线随交换包提交
    scene::SceneSubmission Submission = scene::SceneSubmission::fromScene(Scene);
    Submission.DebugLines = Debug;
    std::fprintf(stderr, "[offline] 渲染帧 0...\n");
    if (!Session.renderFrame(Submission, &UIList, 0)) {
        std::fprintf(stderr, "[offline] 帧 0 渲染失败\n");
        Session.shutdown();
        return false;
    }
    std::fprintf(stderr, "[offline] 渲染帧 1...\n");
    if (!Session.renderFrame(Submission, &UIList, 1)) {
        std::fprintf(stderr, "[offline] 帧 1 渲染失败\n");
        Session.shutdown();
        return false;
    }

    // ⑥ 读回(一次性: readback 消费在途帧, save 不再二次读回)
    std::vector<std::byte> const Pixels = Session.readback();
    if (Pixels.size() != static_cast<size_t>(Settings.Width) * Settings.Height * 4) {
        std::fprintf(stderr, "[offline] 读回失败(字节数 %zu)\n", Pixels.size());
        Session.shutdown();
        return false;
    }

    // ⑦ 冒烟断言: 以右上角像素(UI 窗口之外)为清屏色参考, 统计显著偏离的
    //    像素占比 —— 立方体/地面/UI 应占画面可观比例。
    size_t const RefIndex = (static_cast<size_t>(Settings.Height - 2) * Settings.Width
                             + (Settings.Width - 2)) * 4;
    std::array<std::byte, 4> const Clear{
        Pixels[RefIndex], Pixels[RefIndex + 1], Pixels[RefIndex + 2], Pixels[RefIndex + 3] };
    size_t Different = 0;
    for (size_t I = 0; I + 4 <= Pixels.size(); I += 4) {
        if (std::memcmp(Pixels.data() + I, Clear.data(), 4) != 0) {
            ++Different;
        }
    }
    double const Ratio = static_cast<double>(Different) / (Pixels.size() / 4) * 100.0;
    std::printf("[offline] 非清屏像素占比: %.1f%%\n", Ratio);
    if (Ratio < 5.0) {
        std::fprintf(stderr, "[offline] 输出近似全为清屏色, 渲染疑似未生效\n");
        Session.shutdown();
        return false;
    }

    // ⑧ 平均亮度(RGB 均值 × 255, sRGB 近似): 供 --lights N 点光生效的数值
    //    验证 —— 点光能量经前向+ cluster 列表注入, 平均亮度应随 N 单调上升。
    double Sum = 0.0;
    for (size_t I = 0; I + 3 < Pixels.size(); I += 4) {
        Sum += static_cast<double>(std::to_integer<uint8_t>(Pixels[I]))
             + static_cast<double>(std::to_integer<uint8_t>(Pixels[I + 1]))
             + static_cast<double>(std::to_integer<uint8_t>(Pixels[I + 2]));
    }
    std::printf("[offline] 平均亮度(0-255): %.2f\n", Sum / (3.0 * static_cast<double>(Pixels.size() / 4)));

    // ⑨ 写出(直接经 Sink, 避免 save() 的二次读回)
    offline::PpmImageSink Sink;
    Sink.write(OutputPath, Session.width(), Session.height(),
               offline::EPixelFormat::RGBA8_UNorm, Pixels);

    Session.shutdown();
    std::printf("[offline] 已写出 %s\n", OutputPath.c_str());
    return true;
}

} // namespace

int main(int Argc, char** Argv)
{
    std::string OutputPath = "mirfak_offline.ppm";
    bool EnableShadow = false;
    bool EnableBloom = false;
    int ExtraPointLights = 0;
    for (int I = 1; I < Argc; ++I) {
        std::string_view const Arg = Argv[I];
        if (Arg == "--shadow") {
            EnableShadow = true;
        } else if (Arg == "--bloom") {
            EnableBloom = true;
        } else if (Arg == "--lights") {
            if (I + 1 < Argc) {
                ExtraPointLights = std::atoi(Argv[++I]);
            }
        } else {
            OutputPath = Argv[I];
        }
    }
    std::fprintf(stderr, "[offline] 参数: shadow=%d bloom=%d pointLights=%d\n",
                 EnableShadow ? 1 : 0, EnableBloom ? 1 : 0, ExtraPointLights);
    return RunDemo(OutputPath, EnableShadow, EnableBloom, ExtraPointLights) ? 0 : 1;
}
