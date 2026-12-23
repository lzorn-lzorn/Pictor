// ============================================================================
// OfflineDemo.cpp — mirfak 离线渲染演示(headless → PPM)
// ============================================================================
//
// 无窗口渲染一条完整管线: RHI headless 设备 → 网格注册 → 场景提交 →
// SceneRenderGraph(RDG: 阴影 + GPU 剔除 + 聚类 + 几何 + 调试线 + UI)→ 读回 →
// PPM 输出。同时作为端到端冒烟验证: 检查输出像素确实偏离清屏色(证明 GPU
// 真的画了)。
//
// 用法: MirfakOfflineDemo [输出.ppm] [--shadow] [--bloom] [--lights N] [--material]
//   --shadow  主方向光启用投影(1 级联阴影图)
//   --bloom   启用 Bloom 后处理(强度 0.6)
//   --lights N 在场景中加 N 盏点光(围绕立方体半径 2m 分布, 不同颜色;
//              验证 B2 前向+聚类路径 —— 点光可见、画面更亮); N 取 [0,1024]
//              整数, 非法输入/缺参报错退出(退出码 2)
//   --material 立方体挂红色 PBR 材质(H9 材质接线验证: 模板→实例→Binder→
//              set2 绑定组→按材质 CPU 直绘; 断言画面存在红色主导像素)
//   --transparent 立方体标记半透明(alpha 0.35; #3 透明 pass: 后→前、深度
//              只读、alpha 混合 —— 与不透明相比立方体区域应显著变暗)
//   --spotrect 加 1 盏聚光(锥角软边)+ 1 盏矩形光(MRP 面积光;#6 验证)
//   --tonemap  启用曝光 + ACES 色调映射(#10)
//   --ssao     启用 SSAO(#10; 参数 PostProcess.SsaoParams 默认)
//   --taa      启用 TAA(#10; 抖动 + 历史重投影)
//   --fog      启用高度雾 + 体积雾(#11; 指数高度衰减 + 太阳方向散射)
//   --ssr      启用屏幕空间反射(#12; 视空间 raymarch + 二分细化)
//   --probe    场景加反射探头(立方体上方; #13 捕获 6 面 + 视差校正采样)

#include <mirfak/Mirfak.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>

namespace {

using namespace pictor::mirfak;

bool RunDemo(std::string const& OutputPath, bool EnableShadow, bool EnableBloom,
             int ExtraPointLights, bool EnableMaterial, bool EnableTransparent,
             bool EnableSpotRect, bool EnableTonemap, bool EnableSsao, bool EnableTaa,
             bool EnableFog, bool EnableSsr, bool EnableProbe)
{
    offline::OfflineSettings Settings;
    Settings.Width = 640;
    Settings.Height = 480;
    // 修复 H6: 用 sRGB 渲染目标 —— 硬件在写回时编码 sRGB, 读回字节直通 PPM
    // 即与实时窗口(BGRA8_sRGB 交换链)外观一致; 冒烟断言与亮度统计语义不变。
    Settings.Format = pictor::rhi::EFormat::RGBA8_sRGB;
    Settings.Render.Post.Bloom = EnableBloom;
    if (EnableBloom) {
        Settings.Render.Post.BloomStrength = 0.6f;
    }
    // #10 后处理开关与数值参数。
    Settings.Render.Post.SSAO = EnableSsao;
    Settings.Render.Post.TAA = EnableTaa;
    Settings.Render.Post.SSR = EnableSsr;
    if (EnableTonemap) {
        Settings.Render.PostProcess.Exposure = {1.0f, 0.0f, 0.0f, 0.0f};
        Settings.Render.PostProcess.ToneMapParams = {1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (EnableSsao) {
        Settings.Render.PostProcess.SsaoParams = {1.2f, 2.2f, 1.5f, 0.02f};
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
        .VisibilityMask = 0xFF,
        .CastShadow = true,
    });
    Scene.Meshes.push_back(scene::MeshComponent{
        .Mesh = Plane,
        .LocalToWorld = {},
        .BaseColor = { 0.35f, 0.38f, 0.45f, 1.0f },
        .VisibilityMask = 0xFF,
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

    // ②e #6 聚光 + 矩形光验证: 聚光(锥角软边, 斜照立方体)+ 矩形光(天花板
    //    面板, MRP 面积光)。
    if (EnableSpotRect) {
        scene::LightComponent Spot;
        Spot.Type = scene::ELightType::Spot;
        Spot.Position = { 3.0f, 4.0f, 2.0f };
        Spot.Direction = { -0.5f, -0.8f, -0.3f };
        Spot.Color = { 1.0f, 0.3f, 0.15f };
        Spot.Intensity = 60.0f;
        Spot.Range = 15.0f;
        Spot.InnerCone = 0.55f;
        Spot.OuterCone = 0.35f;
        Spot.CastShadow = false;
        Scene.Lights.push_back(Spot);

        scene::LightComponent Rect;
        Rect.Type = scene::ELightType::Rect;
        Rect.Position = { 0.0f, 3.2f, 0.5f };
        Rect.Direction = { 0.0f, -1.0f, 0.0f };
        Rect.Color = { 0.6f, 0.8f, 1.0f };
        Rect.Intensity = 25.0f;
        Rect.Range = 12.0f;
        Rect.SourceRadius = 1.4f;   // 矩形半宽/半高(复用字段, 见 writeLightsUniforms)
        Rect.CastShadow = false;
        Scene.Lights.push_back(Rect);
        std::printf("[offline] 已添加聚光+矩形光(#6 锥角/MRP 验证; 场景灯光总数 %zu)\n",
                    Scene.Lights.size());
    }

    Scene.Camera.Position = { 0.0f, 2.2f, 4.5f };
    Scene.Camera.LookAt = { 0.0f, 0.8f, 0.0f };
    Scene.Sky.FallbackColor = { 0.10f, 0.15f, 0.25f };

    // ②g #13 反射探头(立方体上方; 捕获 6 面 + 视差校正采样)。
    if (EnableProbe) {
        scene::ReflectionProbeComponent Probe;
        Probe.Position = { 0.0f, 1.6f, 0.0f };
        Probe.HalfExtent = { 2.5f, 2.5f, 2.5f };
        Probe.Resolution = 128;
        Probe.ParallaxCorrected = true;
        Scene.Probes.push_back(Probe);
        std::printf("[offline] 已添加反射探头(#13 捕获 + 视差校正)\n");
    }
    if (EnableFog) {
        Scene.Fog.Enabled = true;
        Scene.Fog.Color = { 0.62f, 0.70f, 0.82f };
        Scene.Fog.Density = 0.012f;
        Scene.Fog.HeightFalloff = 0.25f;
        Scene.Fog.HeightStart = 0.0f;
        Scene.Fog.HeightEnd = 30.0f;
        std::printf("[offline] 已启用高度雾 + 体积雾(#11)\n");
    }

    // ②c H9 材质接线验证: --material 给立方体挂红色 PBR 材质(模板 → 实例 →
    //    Binder 打包 UBO → 几何 pass 按材质分组 set2 绑定)。
    material::MaterialInstanceHandle MaterialInst{};
    if (EnableMaterial) {
        material::MaterialTemplateDesc TemplateDesc;
        TemplateDesc.Name = "DemoRedPbr";
        TemplateDesc.Shader = "scene_unlit";
        TemplateDesc.Domain = material::EMaterialDomain::Surface;
        TemplateDesc.Params.push_back(material::ParamDefault{
            .Name = "BaseColor", .Type = shaders::EParamType::Vec4,
            .Value = {1.0f, 0.12f, 0.05f, 1.0f}});
        TemplateDesc.Params.push_back(material::ParamDefault{
            .Name = "MetallicRoughness", .Type = shaders::EParamType::Vec4,
            .Value = {0.6f, 0.25f, 0.0f, 0.0f}});
        material::MaterialTemplateHandle const Template =
            Backend.materials().createTemplate(TemplateDesc);
        if (!Template.isValid()) {
            std::fprintf(stderr, "[offline] 材质模板创建失败(清单校验不通过?)\n");
            Session.shutdown();
            return false;
        }
        MaterialInst = Backend.materials().createInstance(Template);
        if (!MaterialInst.isValid()) {
            std::fprintf(stderr, "[offline] 材质实例创建失败\n");
            Session.shutdown();
            return false;
        }
        // 材质实例挂到立方体(无效句柄 = 默认材质路径; 有效 = 材质化直绘)。
        Scene.Meshes[0].Material = MaterialInst;
        std::printf("[offline] 立方体已挂红色 PBR 材质(H9 set2 接线验证)\n");
    }

    // ②d #3 透明 pass 验证: 立方体标记半透明(材质 BaseColor.a = 0.35)。
    if (EnableTransparent) {
        Scene.Meshes[0].Transparent = true;
        if (EnableMaterial) {
            Backend.materials().setVec4(MaterialInst, "BaseColor", {1.0f, 0.12f, 0.05f, 0.35f});
        } else {
            Scene.Meshes[0].BaseColor = {0.85f, 0.45f, 0.25f, 0.35f};
        }
        std::printf("[offline] 立方体已标记半透明(alpha 0.35, #3 透明 pass)\n");
    }

    // ③ 调试线: 地面网格
    scene::DebugDrawList Debug;
    Debug.addGrid(4.0f, 1.0f, { 0.25f, 0.28f, 0.35f, 0.6f });

    // ④ UI 覆盖层(立即模式): 面板 + 滑条 + 进度条
    ui::ImmediateContext UI;
    UI.begin(static_cast<float>(Settings.Width), static_cast<float>(Settings.Height), {});
    {
        bool Open = true;
        // 契约(Immediate.hpp): beginWindow 返回 false(关闭点击)时窗口栈已
        // 自平衡, 调用方必须跳过内容且不再调用 endWindow —— 否则嵌套场景下
        // endWindow 会把外层窗口一并出栈(双重出栈)。
        if (UI.beginWindow("Mirfak Offline", { 20.0f, 20.0f, 240.0f, 130.0f }, &Open)) {
            float Speed = 1.0f;
            UI.slider({ 12.0f, 40.0f, 216.0f, 24.0f }, &Speed, 0.0f, 5.0f);
            UI.progressBar({ 12.0f, 78.0f, 216.0f, 14.0f }, 0.6f);
            UI.endWindow();
        }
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

    // ⑦ 冒烟断言: 以右下角像素(UI 窗口在左上, 此处为清屏/天空区)为清屏色
    //    参考 —— 行序自上而下, 行 Height-2 近底行、列 Width-2 近右列, 即
    //    右下角; 统计显著偏离的像素占比, 立方体/地面/UI 应占画面可观比例。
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

    // ⑧b H9 材质接线断言: --material(且非透明)时立方体应为红色主导(材质
    //     UBO 的 BaseColor=(1,0.12,0.05) × 光照后 R 显著大于 G/B)。
    if (EnableMaterial && !EnableTransparent) {
        size_t RedDominant = 0;
        for (size_t I = 0; I + 3 < Pixels.size(); I += 4) {
            float const R = static_cast<float>(std::to_integer<uint8_t>(Pixels[I]));
            float const G = static_cast<float>(std::to_integer<uint8_t>(Pixels[I + 1]));
            float const B = static_cast<float>(std::to_integer<uint8_t>(Pixels[I + 2]));
            if (R > 60.0f && R > G * 1.8f && R > B * 1.8f) {
                ++RedDominant;
            }
        }
        std::printf("[offline] 红色主导像素: %zu\n", RedDominant);
        if (RedDominant < 200) {
            std::fprintf(stderr, "[offline] 红色主导像素过少(%zu), 材质链路疑似未生效\n", RedDominant);
            Session.shutdown();
            return false;
        }
    }

    // ⑨ 写出(直接经 Sink, 避免 save() 的二次读回); H7: 写出失败可检测。
    offline::PpmImageSink Sink;
    if (!Sink.write(OutputPath, Session.width(), Session.height(),
                    offline::EPixelFormat::RGBA8_UNorm, Pixels)) {
        std::fprintf(stderr, "[offline] PPM 写出失败\n");
        Session.shutdown();
        return false;
    }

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
    bool EnableMaterial = false;
    bool EnableTransparent = false;
    bool EnableSpotRect = false;
    bool EnableTonemap = false;
    bool EnableSsao = false;
    bool EnableTaa = false;
    bool EnableFog = false;
    bool EnableSsr = false;
    bool EnableProbe = false;
    int ExtraPointLights = 0;
    // 修复: --lights 解析改用 std::from_chars + 钳制 [0,1024]; 缺参/垃圾输入/
    // 未知参数报错退出(此前 atoi 垃圾输入静默为 0, 未知参数被当输出路径)。
    for (int I = 1; I < Argc; ++I) {
        std::string_view const Arg = Argv[I];
        if (Arg == "--shadow") {
            EnableShadow = true;
        } else if (Arg == "--bloom") {
            EnableBloom = true;
        } else if (Arg == "--material") {
            EnableMaterial = true;
        } else if (Arg == "--transparent") {
            EnableTransparent = true;
        } else if (Arg == "--spotrect") {
            EnableSpotRect = true;
        } else if (Arg == "--tonemap") {
            EnableTonemap = true;
        } else if (Arg == "--ssao") {
            EnableSsao = true;
        } else if (Arg == "--taa") {
            EnableTaa = true;
        } else if (Arg == "--fog") {
            EnableFog = true;
        } else if (Arg == "--ssr") {
            EnableSsr = true;
        } else if (Arg == "--probe") {
            EnableProbe = true;
        } else if (Arg == "--lights") {
            if (I + 1 >= Argc) {
                std::fprintf(stderr, "[offline] --lights 缺少数值参数\n");
                return 2;
            }
            std::string_view const Value = Argv[I + 1];
            int Parsed = 0;
            auto const [Ptr, Ec] = std::from_chars(Value.data(), Value.data() + Value.size(), Parsed);
            if (Ec != std::errc() || Ptr != Value.data() + Value.size()) {
                std::fprintf(stderr, "[offline] --lights 参数 '%s' 不是合法整数\n",
                             std::string(Value).c_str());
                return 2;
            }
            ExtraPointLights = std::clamp(Parsed, 0, 1024);
            ++I;   // 消费数值参数
        } else if (Arg.starts_with('-')) {
            std::fprintf(stderr, "[offline] 未知参数 '%s'\n", std::string(Arg).c_str());
            return 2;
        } else {
            OutputPath = Argv[I];
        }
    }
    std::fprintf(stderr, "[offline] 参数: shadow=%d bloom=%d pointLights=%d material=%d transparent=%d spotrect=%d tonemap=%d ssao=%d taa=%d fog=%d ssr=%d probe=%d\n",
                 EnableShadow ? 1 : 0, EnableBloom ? 1 : 0, ExtraPointLights,
                 EnableMaterial ? 1 : 0, EnableTransparent ? 1 : 0, EnableSpotRect ? 1 : 0,
                 EnableTonemap ? 1 : 0, EnableSsao ? 1 : 0, EnableTaa ? 1 : 0,
                 EnableFog ? 1 : 0, EnableSsr ? 1 : 0, EnableProbe ? 1 : 0);
    return RunDemo(OutputPath, EnableShadow, EnableBloom, ExtraPointLights,
                   EnableMaterial, EnableTransparent, EnableSpotRect,
                   EnableTonemap, EnableSsao, EnableTaa, EnableFog, EnableSsr,
                   EnableProbe) ? 0 : 1;
}
