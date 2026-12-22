//
// DefaultPictorMain.cpp — 仓库默认的 PictorMain: 模块化宿主流程
//
// 与 infra 注入的 main(HostMain.cpp)配合构成默认入口链, 等价于旧版
// "HostMain.cpp 直接内联宿主流程"的行为:
//   main → PictorMain(本 TU) → infra::RunPictorHost → PictorRootEntry
//
// PICTOR_CUSTOM_MAIN=ON 时本 TU 不进入宿主可执行文件, 由使用者自己的
// main 替代(见根 CMakeLists 与 docs/自定义宿主main.md).
//
// 本 TU 包含 PictorMain.hpp 仅取入口契约声明; 宏改名对其无作用(不定义 main).
//

#include <infra/launcher/PictorMain.hpp>

#include <infra/launcher/host/HostRunner.hpp>

int PictorMain(int argc, char** argv) {
    return infra::RunPictorHost(argc, argv);
}
