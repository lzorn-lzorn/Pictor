#pragma once
// ============================================================================
// WorldUnits.hpp — 世界存量单位常量(基准: 厘米 / 千克 / 秒 / 弧度, UE 同款)
// ============================================================================
//
// [约定]
//   引擎世界空间的一切裸 float 长度以厘米为单位(1 世界单位 = 1 cm);
//   质量 = kg, 时间 = s, 角度 = rad。由 {cm, kg, s, rad} 一致推出的派生存量:
//   速度 cm/s、加速度 cm/s²、力 cN(厘牛)、力矩/能量 cN·cm(1e-4 J)、
//   压强 hPa、密度 kg/cm³、转动惯量 kg·cm² —— 与物理引擎(SI)的换算只允许
//   出现在 PhysicsBridge.hpp。
//
// [用法]
//   默认值 / 玩法常量一律引用本文件的命名常量(禁止魔法数字);
//   资产导入 / UI / 物理桥等边界用 <infra/math/units/Units.hpp>
//   的类型化 Quantity 表达。
//
// [与像素无关]
//   世界单位是游戏世界的物理量, 与像素 / 物理像素 / dp 没有任何换算关系;
//   世界 ↔ 屏幕的唯一通道是相机投影矩阵(每帧)。

#include <infra/math/units/Units.hpp>

namespace infra::units::world {

inline constexpr float UnitsPerMeter      = 100.0f;      // 1 m = 100 世界单位(cm)
inline constexpr float UnitsPerCentimeter = 1.0f;        // 基准: 1 世界单位 = 1 cm
inline constexpr float Gravity            = -980.0f;     // cm/s²(UE 同款)
inline constexpr float SpeedOfSound       = 34'300.0f;   // cm/s ≈ 343 m/s(20°C 空气)
inline constexpr float DefaultPlayerHeight = 180.0f;     // 1.8 m 角色
inline constexpr float DefaultCameraNear  = 10.0f;       // 0.1 m
inline constexpr float DefaultCameraFar   = 100'000.0f;  // 1000 m
inline constexpr float DefaultLightRange  = 10'000.0f;   // 100 m
inline constexpr float DefaultShadowBias  = 0.5f;        // 0.5 cm(恰为 UE 默认)

// 编译期自检: 常量与类型化单位换算互证(同一份事实, 两处表达)。
static_assert(Quantity<Meter, float>{1.0f}.to<Centimeter>().Value == UnitsPerMeter);
static_assert(UnitsPerCentimeter == 1.0f);

} // namespace infra::units::world
