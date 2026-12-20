//
// StandardNewDelete.cpp — 全局 operator new/delete 覆盖层(opt-in).
//
// 由 CMake 选项 PICTOR_MEM_OVERRIDE_GLOBAL_NEW(默认 ON)控制是否编译进
// InfraMemory. 静态库的对象文件只有被引用才会被链接器拉入, 因此
// MemoryAllocatorEngine::self() 调用 EnsureStandardNewDeleteLinked()
// 强制引用本翻译单元(关闭选项时该调用被编译期剔除).
//
// 覆盖语义:
//   * new / new[]            → AllocatorFacade::allocate(默认对齐);
//   * 带尺寸 delete           → AllocatorFacade::deallocate(尺寸 + 对齐);
//   * 无尺寸 delete           → AllocatorFacade::deallocateUnknown(页表反查);
//   * C++17 对齐 new/delete(align_val_t) 全量覆盖;
//   * nothrow 变体全量覆盖.
//
// 自举安全性: 分配器自身元数据不经过全局 new(span 池 / dedicated 节点池 /
// 页表 chunk 均来自 BootstrapArena), 因此覆盖后不存在自递归或自锁;
// 事件发射重入由 MemoryEventEmitDepth / tracker 抑制计数防护.
//

#include <infra/memory/MemoryAllocator.hpp>
#include <infra/common/Export.hpp>

#include <cstdlib>
#include <new>

namespace {
using infra::AllocatorFacade;

inline constexpr size_t DefaultNewAlignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
} // namespace

// ---------------- 普通 ----------------

PICTOR_ALLOC_API void *operator new(const std::size_t Count) {
    return AllocatorFacade::allocate(Count == 0 ? 1 : Count, DefaultNewAlignment);
}

PICTOR_ALLOC_API void *operator new[](const std::size_t Count) {
    return ::operator new(Count);
}

PICTOR_ALLOC_API void operator delete(void *Ptr) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

PICTOR_ALLOC_API void operator delete[](void *Ptr) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

PICTOR_ALLOC_API void operator delete(void *Ptr, std::size_t Size) noexcept {
    AllocatorFacade::deallocate(Ptr, Size == 0 ? 1 : Size, DefaultNewAlignment);
}

PICTOR_ALLOC_API void operator delete[](void *Ptr, std::size_t Size) noexcept {
    ::operator delete(Ptr, Size);
}

// ---------------- nothrow ----------------

PICTOR_ALLOC_API void *operator new(const std::size_t Count, const std::nothrow_t &) noexcept {
    return AllocatorFacade::allocateNoThrow(Count == 0 ? 1 : Count, DefaultNewAlignment);
}

PICTOR_ALLOC_API void *operator new[](const std::size_t Count, const std::nothrow_t &) noexcept {
    return ::operator new(Count, std::nothrow);
}

PICTOR_ALLOC_API void operator delete(void *Ptr, const std::nothrow_t &) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

PICTOR_ALLOC_API void operator delete[](void *Ptr, const std::nothrow_t &) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

// ---------------- 对齐 (C++17) ----------------

PICTOR_ALLOC_API void *operator new(std::size_t Count, std::align_val_t Alignment) {
    return AllocatorFacade::allocate(Count == 0 ? 1 : Count, static_cast<size_t>(Alignment));
}

PICTOR_ALLOC_API void *operator new[](std::size_t Count, std::align_val_t Alignment) {
    return ::operator new(Count, Alignment);
}

PICTOR_ALLOC_API void operator delete(void *Ptr, std::align_val_t) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

PICTOR_ALLOC_API void operator delete[](void *Ptr, std::align_val_t) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

PICTOR_ALLOC_API void operator delete(void *Ptr, std::size_t Size, std::align_val_t Alignment) noexcept {
    AllocatorFacade::deallocate(Ptr, Size == 0 ? 1 : Size, static_cast<size_t>(Alignment));
}

PICTOR_ALLOC_API void operator delete[](void *Ptr, std::size_t Size, std::align_val_t Alignment) noexcept {
    ::operator delete(Ptr, Size, Alignment);
}

PICTOR_ALLOC_API void *operator new(std::size_t Count, std::align_val_t Alignment, const std::nothrow_t &) noexcept {
    return AllocatorFacade::allocateNoThrow(Count == 0 ? 1 : Count, static_cast<size_t>(Alignment));
}

PICTOR_ALLOC_API void *operator new[](std::size_t Count, std::align_val_t Alignment, const std::nothrow_t &) noexcept {
    return ::operator new(Count, Alignment, std::nothrow);
}

PICTOR_ALLOC_API void operator delete(void *Ptr, std::align_val_t, const std::nothrow_t &) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

PICTOR_ALLOC_API void operator delete[](void *Ptr, std::align_val_t, const std::nothrow_t &) noexcept {
    AllocatorFacade::deallocateUnknown(Ptr);
}

namespace infra::impl {
// 占位引用: 强制链接器把本对象拉入最终二进制(见文件头说明).
void EnsureStandardNewDeleteLinked() {
}
} // namespace infra::impl
