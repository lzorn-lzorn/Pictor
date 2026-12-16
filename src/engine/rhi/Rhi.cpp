// Rhi.cpp — implementation of the Vulkan RHI.

#include "Rhi.h"

namespace pictor::rhi {

// TODO(Rhi 重构中): 本 TU 暂无实现, 真实 Vulkan 后端随后落地. 当前保留一个
// 占位符号, 使静态库归档生成有效符号表: 空 TU 的归档(Apple ar + LLVM ranlib
// 组合)只含 8 字节空符号表, macOS ld 无法链接, 报
// "archive member '/' not a mach-o file". 真实实现落地后删除本占位.
constinit int RhiModulePlaceholderAnchor = 0;

}  // namespace pictor::rhi
