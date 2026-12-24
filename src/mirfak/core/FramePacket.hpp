#pragma once
// ============================================================================
// FramePacket.hpp — 游戏线程 → 渲染线程帧包(W4 独立渲染线程)
// ============================================================================
//
// 值语义帧包: 游戏线程写入空闲槽位, 渲染线程按序消费(RenderThread 三槽位
// 轮转队列)。在途帧包数 ≤ 队列槽位数; 全部在途时 submitFrame 返回 false
// (丢帧, 不阻塞主线程 —— 事件泵 / watchdog 心跳不受影响)。
//
// 所有权契约:
//   * Submission       游戏线程 move 进包(重负载一次所有权转移, 渲染线程
//                      独占消费);
//   * Ui               游戏线程拷贝/move 进包(不能引用游戏线程持有的 caelum
//                      后端列表 —— 渲染线程独占消费, Changed 语义按投递包);
//   * SettingsSnapshot 游戏线程 setSettings 后下一包写入新快照; 渲染线程
//                      帧首与已应用版本比对, 不一致则 Graph->setSettings
//                      (既有版本失效重编路径)。
//
// 命名遵循 docs/devnote.md: 类型/成员大驼峰, 成员无尾下划线。

#include <cstdint>

#include <mirfak/core/RenderSettings.hpp>
#include <mirfak/scene/Scene.hpp>
#include <mirfak/ui/UI.hpp>

namespace pictor::mirfak {

struct FramePacket
{
    scene::SceneSubmission Submission;        // move 进包(重, 一次所有权转移)
    ui::UISubmission        Ui;               // 拷贝自 caelum 后端列表(值语义, 渲染线程独占消费)
    RenderSettings          SettingsSnapshot; // 快照(游戏线程 setSettings 时也更新包内副本)
    uint64_t                FrameNumber{0};
    bool                    HasUI{false};
    // 帧时钟通道(W6-1): 游戏线程写入, 渲染线程帧首投影到 FrameView。
    float TimeSeconds{0.0f};   // 累计时间(秒; 太阳位置等确定性动画的时间源)
    float DeltaSeconds{0.0f};  // 本帧时长(秒; 雨滴等帧率无关模拟)
};

} // namespace pictor::mirfak
