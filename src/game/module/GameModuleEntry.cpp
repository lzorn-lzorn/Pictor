//
// GameModuleEntry.cpp — game.dll 的 C 链接工厂导出
//
// 引擎经 dlopen/LoadLibrary + dlsym/GetProcAddress 以 PictorCreateSubModule /
// PictorDestroySubModule 取得模块实例(同工具链 C++ ABI, 见
// engine/module/ISubModule.hpp 的 ABI 约定节).
//

#include <game/module/GameModule.hpp>

PICTOR_IMPLEMENT_SUBMODULE(pictor::GameModule)
