#pragma once
// ============================================================================
// HostRunner.hpp — 宿主启动流程(无 main; 入口契约与启动逻辑解耦)
// ============================================================================
//
// main 归谁(infra 注入的 HostMain / 使用者的 main / 改名的 PictorMain)与启动
// 逻辑无关: 统一经 infra::RunPictorHost 执行"解析 --module → 加载根模块 →
// 调用其 C 链接入口 PictorRootEntry"的宿主流程.
//
// 实现见 HostRunner.cpp; 根/游戏模块真实文件名(PICTOR_*_MODULE_NAME)由
// InfraLauncher 目标的编译定义注入, 不硬编码平台后缀.
//

namespace infra {

/**
 * @brief 宿主启动流程: 解析 --module=<路径> → 加载根模块(engine.dll /
 *        game.dll)→ 调用其 C 链接入口 PictorRootEntry → 句柄析构自动卸载.
 * @param Argc / Argv 原样转发的命令行参数
 * @return 根模块入口的退出码; 加载/解析失败返回 1
 */
int RunPictorHost(int Argc, char** Argv);

} // namespace infra
