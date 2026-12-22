//
// HostMain.cpp — infra 注入的真实 main(InfraMain 静态库, SDLmain 同构)
//
// 本 TU 是框架入口注入点: 提供真实 main, 转发给使用者的 PictorMain.
// 使用者 TU 包含 <infra/launcher/PictorMain.hpp> 后, 其 main 被改名为
// PictorMain; 本 TU 编译时定义 PICTOR_MAIN_HANDLED, 自身不参与改名.
//
// 入口链(仓库默认构建):
//   main(本 TU) → PictorMain(DefaultPictorMain.cpp) → infra::RunPictorHost
//   → PictorRootEntry(engine.dll / game.dll)
//
// PICTOR_CUSTOM_MAIN=ON / PICTOR_MAIN_HANDLED 路径不链接本库, 使用者自持
// 真实 main(见根 CMakeLists 与 <infra/launcher/PictorMain.hpp>).
//

// 本 TU 提供真实 main, 即使被间接包含也保持不注入不改名.
#define PICTOR_MAIN_HANDLED
#include <infra/launcher/PictorMain.hpp>

int main(int argc, char** argv) {
    return PictorMain(argc, argv);
}
