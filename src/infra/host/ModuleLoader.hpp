#pragma once
// ============================================================================
// ModuleLoader.hpp — 平台动态库加载封装(LoadLibrary / dlopen 的 RAII 门面)
// ============================================================================
//
// 职责边界: 只负责"加载 / 取符号 / 卸载"三个原语与错误转译; 模块语义
// (生命周期 / 依赖 / 版本握手)由消费方(引擎 ModuleManager / 宿主 Pictor)决定.
// 错误走 infra::TaskError 值通道, 不抛异常.
//
// 平台差异(全部收在本文件对应的 .cpp):
//   Windows: LoadLibraryW / GetProcAddress / FreeLibrary
//   POSIX:   dlopen(RTLD_NOW | RTLD_LOCAL) / dlsym / dlclose
//
// 卸载契约: 句柄析构时卸载; 消费方必须保证卸载前没有悬垂的符号引用
// (函数指针 / 对象指针均已不再使用).

#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <string_view>

#include <infra/task/TaskError.hpp>

namespace infra {

/**
 * @brief 动态库句柄(移动语义, 不可拷贝; 析构自动卸载).
 */
class ModuleHandle {
public:
    /**
     * @brief 加载动态库.
     * @param Path 库路径(相对路径按平台加载器搜索规则解析)
     * @return 句柄; 失败返回错误(含平台错误码/文本)
     */
    static std::expected<ModuleHandle, TaskError> load(std::filesystem::path const& Path) noexcept;

    ModuleHandle(ModuleHandle&& Other) noexcept;
    ModuleHandle& operator=(ModuleHandle&& Other) noexcept;
    ~ModuleHandle();

    ModuleHandle(ModuleHandle const&) = delete;
    ModuleHandle& operator=(ModuleHandle const&) = delete;

    /**
     * @brief 按名解析符号.
     * @param Name 符号名(动态库须以未修饰名导出, 如 extern "C")
     * @return 符号地址; 未找到返回错误
     */
    [[nodiscard]] std::expected<void*, TaskError> resolveSymbol(std::string_view Name) const noexcept;

    /**
     * @brief 底层句柄(HMODULE / void*); 仅供平台特定诊断, 业务代码不应依赖.
     */
    [[nodiscard]] void* rawHandle() const noexcept { return Handle; }

private:
    explicit ModuleHandle(void* InHandle) noexcept;
    void release() noexcept;

    void* Handle;
};

/**
 * @brief 类型安全符号解析: 名字 → 具体函数指针类型.
 * @tparam FunctionType 目标函数类型(如 int(*)(int, char**))
 * @param Module 已加载的动态库句柄
 * @param Name 符号名
 * @return 函数指针; 未找到返回错误
 * @note 经 void* 中转(memcpy), 规避函数指针与对象指针直接互转的
 *       实现定义行为与编译器告警.
 */
template <typename FunctionType>
[[nodiscard]] std::expected<FunctionType, TaskError>
loadModuleSymbol(ModuleHandle const& Module, std::string_view Name) noexcept {
    auto Symbol = Module.resolveSymbol(Name);
    if (!Symbol) {
        return std::unexpected(Symbol.error());
    }
    static_assert(sizeof(FunctionType) == sizeof(void*),
                  "函数指针与对象指针尺寸不一致的平台上无法解析符号");
    void* Address = *Symbol;
    FunctionType Result;
    std::memcpy(&Result, &Address, sizeof(Address));
    return Result;
}

} // namespace infra
