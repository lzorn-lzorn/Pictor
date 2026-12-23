#pragma once
// ============================================================================
// PictorMain.hpp — 宿主入口契约(SDL_main.h 同款宏开关)
// ============================================================================
//
// 谁提供真实 main, 由 PICTOR_MAIN_HANDLED 决定(与 SDL_MAIN_HANDLED 同语义):
//
//   未定义 PICTOR_MAIN_HANDLED(默认, 框架注入):
//     本头把使用者的 main 改名为 PictorMain; 链接 InfraMain 静态库后,
//     由 infra 提供的真实 main(infra/launcher/host/HostMain.cpp)转发调用
//     PictorMain —— 使用者照常写 int main(int argc, char** argv), 常见写法:
//         return infra::RunPictorHost(argc, argv);   // 模块化宿主流程
//     或自行驱动 infra::InfraDriver(完全自定义生命周期 / 无窗口工具;
//     分阶段初始化 API 见 docs/自定义宿主main.md §3).
//
//   定义 PICTOR_MAIN_HANDLED(使用者自持入口):
//     不注入不改名; 使用者提供真实 main, 不链接 InfraMain.
//     (仓库内对应 CMake 选项 PICTOR_CUSTOM_MAIN=ON, 见根 CMakeLists)
//
// 使用约定:
//   * 使用方 TU 必须先包含本头再定义 main(宏改名只影响其后的定义);
//   * main 必须用 int main(int argc, char** argv) 签名;
//   * 改名后 PictorMain 失去 main 的隐式 return 0 语义, 必须显式 return;
//   * 本头绝不进入 <infra/Infra.hpp> 伞形头(SDL 同款规则: SDL.h 不自动
//     包含 SDL_main.h), 否则测试 / 第三方 TU 的 main 会被一并改名.
//

#if !defined(PICTOR_MAIN_HANDLED)
#  define main PictorMain
#endif

// 入口契约声明(无论是否改名, InfraMain 与使用方 TU 均须一致).
int PictorMain(int argc, char** argv);
