// sponza.frag.hlsl — Sponza 材质片元阶段(自 assets/shaders/TextureFrag.glsl 翻译)
//
// GLSL 原版 → HLSL 翻译映射:
//   uniform sampler2D tex          → set2/binding1 AlbedoTex(组合图像采样器)
//   in vec2 vertUV                 → TEXCOORD0
//   uniform vec3 ka                → Material.BaseColor.rgb(材质 UBO 成员)
//   uniform float transp           → Material.Params.y(不透明度乘数, 缺省 1)
//   if (diffuse.a == 0) discard    → alpha 测试(< 0.5 丢弃; 遮罩贴图参与)
//   fragColour = vec4(ka,transp)*diffuse → 颜色 = ka × 贴图 × 光照
//
// 引擎扩展(原版无光照; 太阳东升西落/全局光照需要, 见 SceneShaderLayout.hpp):
//   * 光照 = Frame.Ambient 环境光 + 方向光 N·L(Lights.Count == 0 时回退
//     默认主光; 无阴影采样 —— 原版无阴影, 场景阴影由 scene_depth 生成,
//     本着色器不消费);
//   * 法线贴图: 原版无, 对应 Sponza 的 map_bump(ddn 导数法线)槽位
//     set2/binding2 NormalTex, 屏幕空间导数 TBN 扰动;
//   * 遮罩贴图: 原版以 diffuse.a 做 cutout, Sponza 树叶以 map_d 提供
//     alpha 通道 → set2/binding3 MaskTex, alpha = albedo.a × mask.r;
//   * 自发光: Material.Emissive(原版无; Sponza 的 Ke 全 0, 预留)。
// 材质参数开关位掩码(Material.Params.x): 1 = Albedo, 2 = Normal, 4 = Mask。

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;    // near, far, width, height
    float4   FrameParams;   // frameIndex, time, shadowEnabled, ShadowMapSize
    float4   Ambient;       // rgb, pad
    float4   PostProcess[4];
    float4x4 PrevViewProj;
    float4   JitterParams;
    float4   PadTail;
    float4   FogParams[2];
    float4   SsrParams;
};

struct SceneLightEntry
{
    float4     ColorIntensity;     // rgb × 强度, w = Range
    float4     DirOrPos;           // 方向光 = dir.xyz, 点/聚/矩形 = pos.xyz, w = Type
    float4     DirOrPos2;
    float4     DirOrPos3;
    float4     ConeParams;
    float4x4   ShadowViewProj;
};

struct SceneLights
{
    uint    Count;
    uint    ShadowLightIndex;
    uint    Pad0;
    uint    Pad1;
    SceneLightEntry Lights[64];
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);
[[vk::binding(1, 0)]] ConstantBuffer<SceneLights> Lights : register(b1);

// set2 = 材质专用集合(SceneShaderLayout.hpp H9 契约; UBO 变量名以 "Material"
// 开头, ShaderReflect 按此约定反射 MaterialUboBinding/MaterialSet)。
struct SceneMaterial
{
    float4 BaseColor;          // rgb = ka(原版环境色乘数), a = 预留
    float4 MetallicRoughness;  // 预留(本着色器未消费; 布局与场景契约一致)
    float4 Emissive;           // rgb + 强度
    float4 Params;             // x = 纹理开关位掩码, y = transp(不透明度乘数)
};

[[vk::binding(0, 2)]] ConstantBuffer<SceneMaterial> Material : register(b0, space2);
[[vk::binding(1, 2)]] Texture2D AlbedoTex    : register(t1, space2);
[[vk::binding(1, 2)]] SamplerState AlbedoSampler : register(s1, space2);
[[vk::binding(2, 2)]] Texture2D NormalTex    : register(t2, space2);
[[vk::binding(2, 2)]] SamplerState NormalSampler : register(s2, space2);
[[vk::binding(3, 2)]] Texture2D MaskTex      : register(t3, space2);
[[vk::binding(3, 2)]] SamplerState MaskSampler : register(s3, space2);

struct PSInput
{
    float4 Position  : SV_Position;
    float3 Normal    : NORMAL0;
    float4 Color     : COLOR0;
    float3 WorldPos  : TEXCOORD1;
    float2 UV        : TEXCOORD0;
};

float4 main(PSInput Input) : SV_Target
{
    uint Flags = uint(Material.Params.x + 0.5);
    bool HasAlbedo = (Flags & 1u) != 0u;
    bool HasNormal = (Flags & 2u) != 0u;
    bool HasMask   = (Flags & 4u) != 0u;

    // 原版: vec4 diffuse = texture(tex, vertUV);
    float4 Diffuse = float4(1.0, 1.0, 1.0, 1.0);
    if (HasAlbedo)
    {
        Diffuse = AlbedoTex.Sample(AlbedoSampler, Input.UV);
    }

    // 原版: if (diffuse.a == 0) discard(遮罩贴图与 diffuse.a 相乘)。
    float MaskAlpha = HasMask ? MaskTex.Sample(MaskSampler, Input.UV).r : 1.0;
    float Alpha = Diffuse.a * MaskAlpha;
    if (Alpha < 0.5)
    {
        discard;
    }

    // 法线: 原版无; 法线贴图按屏幕空间导数 TBN 扰动(与 scene_unlit 同约定)。
    float3 N = Input.Normal;
    float NLen = dot(N, N);
    if (HasNormal && NLen > 1e-8f)
    {
        float3 Tn = NormalTex.Sample(NormalSampler, Input.UV).xyz * 2.0 - 1.0;
        float3 Dpdx = ddx(Input.WorldPos);
        float3 Dpdy = ddy(Input.WorldPos);
        float2 Duvdx = ddx(Input.UV);
        float2 Duvdy = ddy(Input.UV);
        float3 T = normalize(Dpdx);
        float3 Nn = normalize(N);
        T = normalize(T - Nn * dot(Nn, T));
        float Det = Duvdx.x * Duvdy.y - Duvdx.y * Duvdy.x;
        float3 B = normalize((Dpdy - Dpdx * (Duvdy.x / max(abs(Duvdx.x), 1e-8f))) * (Det >= 0.0 ? 1.0 : -1.0));
        B = normalize(B - Nn * dot(Nn, B) - T * dot(T, B));
        N = normalize(Tn.x * T + Tn.y * B + Tn.z * Nn);
    }
    NLen = dot(N, N);
    N = NLen > 1e-8f ? N * rsqrt(NLen) : float3(0.0, 0.0, 0.0);

    // 光照扩展: 环境光 + 方向光(太阳)。
    float3 Lighting = Frame.Ambient.rgb;
    float3 SunDir = float3(0.3, 1.0, 0.2);
    float3 SunColor = float3(0.6, 0.6, 0.6);
    if (Lights.Count == 0u)
    {
        float NoL = max(dot(N, normalize(SunDir)), 0.0);
        Lighting += SunColor * NoL;
    }
    else
    {
        [loop]
        for (uint I = 0; I < Lights.Count; ++I)
        {
            SceneLightEntry Entry = Lights.Lights[I];
            if (Entry.DirOrPos.w > 0.5)
            {
                continue;   // 点/聚/矩形光: 本着色器只消费方向光
            }
            float3 DirVec = Entry.DirOrPos.xyz;
            float DirLen = length(DirVec);
            float3 L = DirLen > 1e-8 ? DirVec / DirLen : float3(0.0, -1.0, 0.0);
            float NoL = max(dot(N, L), 0.0);
            Lighting += Entry.ColorIntensity.rgb * NoL;
        }
    }

    // 原版: fragColour = vec4(ka, transp) * diffuse(ka → BaseColor.rgb,
    // transp → Params.y)。顶点色调制保留(原版无, 引擎实例 BaseColor)。
    float Transp = Material.Params.y;
    float3 Base = Diffuse.rgb * Input.Color.rgb * Material.BaseColor.rgb;
    float3 Emissive = Material.Emissive.rgb * Material.Emissive.a;
    float3 Color = Base * Lighting + Emissive;
    return float4(Color, Alpha * Transp);
}
