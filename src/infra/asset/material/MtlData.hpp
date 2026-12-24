#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// MtlData.hpp — 格式无关的 CPU 材质库中间表示(infra/asset 模块)
// ============================================================================
//
// [定位]
//   Wavefront MTL(材质模板库)的通用 CPU 结构: 与 MeshData/SceneData 同层,
//   翻译器(MtlTranslator)把 .mtl 文本翻译成它, 构建层编码进 Asset 负载,
//   消费方(渲染/资产组装)经 codec 解出。贴图引用只保留路径文本(相对 MTL
//   所在目录; '\' 统一归一为 '/'), 不内嵌像素 —— 像素经 Texture 类别资产
//   另行导入, 依赖表由翻译器登记(Canonical Url)。
//
// [二进制封装(PMT1, 小端; 与 PAS1/PMS1/PSC1 同风格)]
//   +0  u32 Magic        'PMT1' = 0x31544D50
//   +4  u16 Version      当前 1
//   +6  u16 Flags        保留(必须为 0, 未识别位显式拒绝)
//   +8  u32 Reserved     对齐保留(0)
//   +12 u32 NameLen      库名 UTF-8 字节数
//   +16 NameBytes        库名
//   其后 u32 MaterialCount, 每个材质:
//     u16 NameLen + 名称字节
//     12×f32 Ka Kd Ks Ke(各 3 分量)
//     4×f32  Ns Ni d Tr
//     u32    Illum
//     6 条路径(MapKa/MapKd/MapD/MapBump/MapKs/MapNs):
//       u16 PathLen + 路径字节(空 = 长度 0)
//   硬上限: 材质数 ≤ 65536, 名称 ≤ 4095 字节, 贴图路径 ≤ 1023 字节,
//   总长必须精确匹配。
//
// [线程契约] 值语义; serialize/deserialize 为纯函数, 任意线程可调用。

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::asset {

/** @brief 单条 MTL 材质(新材质描述; 数值缺省与 Wavefront 规范一致)。 */
struct MtlMaterial {
    std::string Name;
    std::array<float, 3> Ka{0.588f, 0.588f, 0.588f};   // 环境色(与 Sponza 惯例一致)
    std::array<float, 3> Kd{0.588f, 0.588f, 0.588f};   // 漫反射色
    std::array<float, 3> Ks{0.0f, 0.0f, 0.0f};         // 高光色
    std::array<float, 3> Ke{0.0f, 0.0f, 0.0f};         // 自发光色
    float Ns{10.0f};   // 高光指数
    float Ni{1.5f};    // 折射率
    float d{1.0f};     // 溶解(不透明度)
    float Tr{0.0f};    // 透明度(1 - d; 与 d 互为补集语义, 仅记录)
    uint32_t Illum{2}; // 光照模型编号

    std::string MapKa;    // 环境贴图(路径; 空 = 无)
    std::string MapKd;    // 漫反射贴图(map_Kd; 主要颜色贴图)
    std::string MapD;     // 溶解/遮罩贴图(map_d; 常用于 alpha 测试)
    std::string MapBump;  // 凹凸/法线贴图(map_bump 或 bump; Sponza 为 ddn 导数法线)
    std::string MapKs;    // 高光贴图
    std::string MapNs;    // 高光指数贴图
};

/** @brief 材质库: 命名材质集合(.mtl 文件内容)。 */
struct PICTOR_CORE_API MtlData {
    std::string Name;
    std::vector<MtlMaterial> Materials;

    /** @brief 按名字查找(找不到返回 nullptr)。 */
    [[nodiscard]] MtlMaterial const* find(std::string_view Name) const noexcept;

    /** @brief 序列化为 PMT1 二进制(确定性: 固定布局, 无时间戳)。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从 PMT1 二进制反序列化(全量界内校验; 拒绝截断/越界/未知位)。 */
    [[nodiscard]] static std::expected<MtlData, std::string>
    deserialize(std::span<std::byte const> Bytes) noexcept;
};

} // namespace infra::asset
