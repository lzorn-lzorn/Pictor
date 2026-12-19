#pragma once
// ============================================================================
// Export.hpp — 动态库边界导出宏(核心静态库 → Engine.dll → 消费方)
// ============================================================================
//
// 模块体系下静态核心(Infra / Mirfak / Caelum / Rhi)内嵌于 Engine.dll(路径 A)
// 或 Game.dll(路径 B)。Windows 上 C++ 符号跨 DLL 必须显式导出/导入:
//
//   * PICTOR_CORE_EXPORT: 该 TU 所属映像内包含核心的符号定义(核心静态库编译、
//     Engine 自身 TU、路径 B 的 Game 整库)—— 以 __declspec(dllexport) 编译,
//     静态库对象经 /EXPORT 指令进入最终映像的导出表;
//   * PICTOR_CORE_IMPORT: 该 TU 仅消费 Engine.dll 导出的符号(路径 A 的
//     Game.dll)—— __declspec(dllimport), 经 Engine 导入库的 __imp_ 引用对接;
//   * 两者都未定义: 静态链接(ELF/Mach-O 默认可见; 纯静态构建)。
//
// 构建定义由 CMake 注入(根 CMakeLists: EXPORT 全局; 路径 A 的 Game: IMPORT
// 覆盖)。同工具链 C++ ABI 约定不变: 导出/导入只解决符号可见性, 不引入 C ABI。
//
// 注意: Windows 上导出类/函数的定义必须与声明一致 —— 静态核心的每个编译目标
// 都必须带 PICTOR_CORE_EXPORT, 否则链接期出现 LNK2001/LNK2019。
//
// 消费方(C++ 工具链)使用时的约束(与 ISubModule.hpp 的 ABI 约定节一致):
//   * 与引擎同一工具链、同一 CRT(/MD)、同一配置编译;
//   * 不在 C++ 对象上跨 DLL 传递异常(业务错误走值通道)。

#if defined(_WIN32)
#  if defined(PICTOR_CORE_IMPORT)
#    define PICTOR_CORE_API __declspec(dllimport)
#  elif defined(PICTOR_CORE_EXPORT)
#    define PICTOR_CORE_API __declspec(dllexport)
#  else
#    define PICTOR_CORE_API
#  endif
#else
#  if defined(__GNUC__) || defined(__clang__)
#    define PICTOR_CORE_API __attribute__((visibility("default")))
#  else
#    define PICTOR_CORE_API
#  endif
#endif

// 全局 operator new/delete 的导出宏(进程内单一分配器, 见 StandardNewDelete.cpp
// 与 engine/CMakeLists.txt 的 /EXPORT 段):
//   * Windows: 直接 dllexport 会与 <new> 的声明冲突(C2375), 因此本宏为空,
//     改由链接器 /EXPORT: 修饰名导出;
//   * ELF / Mach-O: 显式 default 可见性, 保证符号进入 Engine 动态库的导出表,
//     消费方 Game 链接 Engine(形成 DT_NEEDED / 两级命名空间)后, 其 operator
//     new/delete 解析到 Engine 的实现 → 整个进程共用一套分配器。
#if defined(_WIN32)
#  define PICTOR_ALLOC_API
#elif defined(__GNUC__) || defined(__clang__)
#  define PICTOR_ALLOC_API __attribute__((visibility("default")))
#else
#  define PICTOR_ALLOC_API
#endif
