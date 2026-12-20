//
// ModuleLoader.cpp — 平台动态库加载封装实现
//

#include <infra/launcher/host/ModuleLoader.hpp>

#include <string>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace infra {

ModuleHandle::ModuleHandle(void* InHandle) noexcept
    : Handle(InHandle) {
}

ModuleHandle::ModuleHandle(ModuleHandle&& Other) noexcept
    : Handle(Other.Handle) {
    Other.Handle = nullptr;
}

ModuleHandle& ModuleHandle::operator=(ModuleHandle&& Other) noexcept {
    if (this != &Other) {
        release();
        Handle = Other.Handle;
        Other.Handle = nullptr;
    }
    return *this;
}

ModuleHandle::~ModuleHandle() {
    release();
}

void ModuleHandle::release() noexcept {
    if (!Handle) {
        return;
    }
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(Handle));
#else
    dlclose(Handle);
#endif
    Handle = nullptr;
}

std::expected<ModuleHandle, TaskError> ModuleHandle::load(std::filesystem::path const& Path) noexcept {
#if defined(_WIN32)
    HMODULE const Loaded = LoadLibraryW(Path.c_str());
    if (!Loaded) {
        return std::unexpected(makeScopeFailedError(
            "加载动态库失败: " + Path.string() +
            " (Win32 错误 " + std::to_string(GetLastError()) + ")"));
    }
#else
    void* const Loaded = dlopen(Path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!Loaded) {
        return std::unexpected(makeScopeFailedError(
            "加载动态库失败: " + Path.string() + " — " + dlerror()));
    }
#endif
    return ModuleHandle(Loaded);
}

std::expected<void*, TaskError> ModuleHandle::resolveSymbol(std::string_view const Name) const noexcept {
    if (!Handle) {
        return std::unexpected(makeScopeFailedError("动态库句柄为空, 无法解析符号"));
    }
    std::string const SymbolName(Name);
#if defined(_WIN32)
    FARPROC const Procedure = GetProcAddress(static_cast<HMODULE>(Handle), SymbolName.c_str());
    if (!Procedure) {
        return std::unexpected(makeScopeFailedError(
            "符号未找到: " + SymbolName +
            " (Win32 错误 " + std::to_string(GetLastError()) + ")"));
    }
    void* Address = nullptr;
    std::memcpy(&Address, &Procedure, sizeof(Procedure));
    return Address;
#else
    void* const Address = dlsym(Handle, SymbolName.c_str());
    if (!Address) {
        return std::unexpected(makeScopeFailedError(
            "符号未找到: " + SymbolName + " — " + dlerror()));
    }
    return Address;
#endif
}

} // namespace infra
