#pragma once
// =============================================================================
//  WasmRuntime.hpp —— WAMR 运行时封装 + Zig 工具链
//
//  职责:
//   * WasmRuntime  : wasm_runtime_full_init / load / instantiate / 调 _start /
//                    异常报告 / 完整拆解。native 符号表由 WasmHostAbi 提供。
//   * ZigToolchain : 定位 zig 编译器; 调用 `zig build --prefix <wasmDir>` 把
//                    script/src/*.zig 编译成 script/wasm/bin/<name>.wasm
//                    (zig 自身缓存保证增量; 找不到编译器则回退到已缓存字节码)。
// =============================================================================

#include <wasm_export.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <infra/wasm/WasmHost.hpp>

namespace infra {

namespace fs = std::filesystem;

// ───────────────────────── Zig 工具链 ─────────────────────────

class ZigToolchain {
public:
    /** 定位 zig: 命令行参数 > 环境变量 PICTOR_ZIG > PATH > 已知路径 */
    [[nodiscard]] static std::string findZig(std::string_view CliPath = {}) {
        auto Exists = [](const std::string &Path) {
            std::error_code Ec;
            return !Path.empty() && fs::exists(Path, Ec);
        };
        if (!CliPath.empty() && Exists(std::string{CliPath}))
            return std::string{CliPath};
        if (const char *Env = std::getenv("PICTOR_ZIG"); Env && Exists(Env))
            return Env;
        if (const char *PathEnv = std::getenv("PATH")) {
            const char Separator = pathListSeparator();
            const std::string ExeName = std::string{"zig"} + executableSuffix();
            for (std::string_view Part : splitView(PathEnv, Separator)) {
                const fs::path Candidate =
                    fs::path{std::string{Part}} / fs::path{ExeName};
                if (Exists(Candidate.string()))
                    return Candidate.string();
            }
        }
        // 已知安装位置兜底
        for (const char *Path : {"E:\\zig-x86_64-windows-0.17.0\\zig.exe",
                                 "E:\\zig-x86_64-windows-0.16.0\\zig.exe",
                                 "C:\\zig\\zig.exe",
                                 "C:\\Program Files\\zig\\zig.exe",
                                 "/usr/local/bin/zig"}) {
            if (Exists(Path))
                return Path;
        }
        return {};
    }

    /**
     * @brief 编译 script/ 工程: <zig> build --prefix <wasmPrefix>
     * @param Zig zig 编译器路径
     * @param ScriptDir script 目录(含 build.zig)
     * @param WasmPrefix 字节码输出前缀(产物在 <prefix>/bin/<name>.wasm)
     * @param Log 捕获 zig 输出(成功与失败均写入)
     * @return 是否成功
     */
    [[nodiscard]] static bool compileProject(const std::string &Zig, const fs::path &ScriptDir,
                                             const fs::path &WasmPrefix, std::string &Log) {
        if (!fs::exists(ScriptDir / "build.zig")) {
            Log = "script/build.zig not found";
            return false;
        }
        std::error_code Ec;
        fs::create_directories(WasmPrefix, Ec);

        const fs::path AbsScript = fs::absolute(ScriptDir, Ec);
        const fs::path AbsPrefix = fs::absolute(WasmPrefix, Ec);
        const fs::path LogFile = AbsPrefix / "_zig_build.log";
        // 全局缓存固定在字节码缓存旁: 构建与机器级 zig 缓存隔离(可移植、
        // 不受用户 LOCALAPPDATA 权限/并发影响), 目录随 --prefix 一起清理
        const fs::path GlobalCache = AbsPrefix / "zig-cache";
#ifdef _WIN32
        // Windows: system() 经 cmd /c 执行, 先切 cwd 再跑 zig build
        std::string Command = "cd /d \"" + AbsScript.string() + "\" && set \"ZIG_GLOBAL_CACHE_DIR=" +
                              GlobalCache.string() + "\" && \"" + Zig +
                              "\" build --prefix \"" + AbsPrefix.string() + "\" > \"" +
                              LogFile.string() + "\" 2>&1";
#else
        std::string Command = "cd \"" + AbsScript.string() +
                              "\" && ZIG_GLOBAL_CACHE_DIR=\"" + GlobalCache.string() + "\" \"" +
                              Zig + "\" build --prefix \"" + AbsPrefix.string() + "\" > \"" +
                              LogFile.string() + "\" 2>&1";
#endif
        const int Code = std::system(Command.c_str());
        {
            std::ifstream In(LogFile);
            Log.assign(std::istreambuf_iterator<char>(In), {});
        }
        if (Code != 0) {
            Log += "\n[zig exit code " + std::to_string(Code) + "]";
            return false;
        }
        return true;
    }

    /** 列出 <prefix>/bin/*.wasm(按名排序) */
    [[nodiscard]] static std::vector<fs::path> listWasmArtifacts(const fs::path &WasmPrefix) {
        std::vector<fs::path> Out;
        std::error_code Ec;
        const fs::path Bin = WasmPrefix / "bin";
        if (!fs::exists(Bin, Ec))
            return Out;
        for (const auto &Entry : fs::directory_iterator(Bin, Ec)) {
            if (Entry.path().extension() == ".wasm")
                Out.push_back(Entry.path());
        }
        std::sort(Out.begin(), Out.end());
        return Out;
    }

    /**
     * @brief 扫描 script/src/*.zig 并生成 build.zig(Zig 0.17 的 std.Io 重构后
     *        目录扫描很繁琐, 由宿主生成静态构建脚本更可靠; 新增脚本即生效)
     */
    [[nodiscard]] static std::string generateBuildZig(const fs::path &ScriptDir) {
        std::vector<std::string> Scripts;
        std::error_code Ec;
        const fs::path Src = ScriptDir / "src";
        if (fs::exists(Src, Ec)) {
            for (const auto &Entry : fs::directory_iterator(Src, Ec)) {
                if (Entry.path().extension() == ".zig")
                    Scripts.push_back(Entry.path().filename().string());
            }
            std::sort(Scripts.begin(), Scripts.end());
        }
        std::string Source;
        Source += "//! 由宿主(WasmRuntime/ZigToolchain)扫描 script/src/ 后生成, 请勿手工修改。\n";
        Source += "//! 每个 .zig 脚本编译为独立的 wasm32-freestanding 可执行模块,\n";
        Source += "//! 安装到 <prefix>/bin/<name>.wasm(字节码缓存目录 script/wasm/)。\n";
        Source += "const std = @import(\"std\");\n\n";
        Source += "pub fn build(b: *std.Build) void {\n";
        Source += "    const target = b.resolveTargetQuery(.{\n";
        Source += "        .cpu_arch = .wasm32,\n";
        Source += "        .os_tag = .freestanding,\n";
        Source += "    });\n";
        Source += "    const optimize = b.standardOptimizeOption(.{\n";
        Source += "        .preferred_optimize_mode = .ReleaseSmall,\n";
        Source += "    });\n\n";
        Source += "    // 宿主反射生成的绑定, 以具名模块暴露(脚本内 @import(\"pictor\"))\n";
        Source += "    const pictor_mod = b.createModule(.{\n";
        Source += "        .root_source_file = b.path(\"binding/pictor.zig\"),\n";
        Source += "        .target = target,\n";
        Source += "        .optimize = optimize,\n";
        Source += "    });\n\n";
        for (const std::string &Name : Scripts) {
            const std::string Stem = Name.substr(0, Name.size() - 4);
            Source += "    {\n";
            Source += "        const exe = b.addExecutable(.{\n";
            Source += "            .name = \"" + Stem + "\",\n";
            Source += "            .root_module = b.createModule(.{\n";
            Source += "                .root_source_file = b.path(\"src/" + Name + "\"),\n";
            Source += "                .target = target,\n";
            Source += "                .optimize = optimize,\n";
            Source += "                .imports = &.{.{ .name = \"pictor\", .module = pictor_mod }},\n";
            Source += "            }),\n";
            Source += "        });\n";
            Source += "        exe.export_memory = true; // 宿主按 wasm 线性内存读写字符串\n";
            Source += "        exe.stack_size = 256 * 1024; // 栈优先布局, 决定数据段偏移\n";
            Source += "        b.installArtifact(exe);\n";
            Source += "    }\n";
        }
        Source += "}\n";
        return Source;
    }

private:
    [[nodiscard]] static std::vector<std::string_view> splitView(std::string_view Text,
                                                                char Delimiter) {
        std::vector<std::string_view> Out;
        size_t Start = 0;
        while (Start <= Text.size()) {
            const size_t Pos = Text.find(Delimiter, Start);
            Out.push_back(Text.substr(Start, Pos == std::string_view::npos
                                                ? Text.size() - Start
                                                : Pos - Start));
            if (Pos == std::string_view::npos)
                break;
            Start = Pos + 1;
        }
        return Out;
    }

    [[nodiscard]] static char pathListSeparator() {
#ifdef _WIN32
        return ';';
#else
        return ':';
#endif
    }

    [[nodiscard]] static const char *executableSuffix() {
#ifdef _WIN32
        return ".exe";
#else
        return "";
#endif
    }
};

// ───────────────────────── WAMR 运行时 ─────────────────────────

class WasmRuntime {
public:
    explicit WasmRuntime(WasmHostAbi &Abi) : Abi(Abi) {
    }

    ~WasmRuntime() {
        teardownInstance();
        if (Initialized)
            wasm_runtime_destroy();
    }

    WasmRuntime(const WasmRuntime &) = delete;
    WasmRuntime &operator=(const WasmRuntime &) = delete;

    [[nodiscard]] bool init(std::string &Error) {
        RuntimeInitArgs InitArgs{};
        InitArgs.mem_alloc_type = Alloc_With_System_Allocator;
        InitArgs.n_native_symbols =
            static_cast<uint32_t>(Abi.nativeSymbols().size());
        InitArgs.native_module_name = "env";
        InitArgs.native_symbols = Abi.nativeSymbols().data();
        if (!wasm_runtime_full_init(&InitArgs)) {
            Error = "wasm_runtime_full_init failed";
            return false;
        }
        Initialized = true;
        // C++ 异常(0xe06d7363)经宿主错误通道处理, 抑制 WAMR 向量异常处理器的
        // WARNING 级防御打印(异常仍会继续传播到宿主的 C++ catch)
        wasm_runtime_set_log_level(WASM_LOG_LEVEL_ERROR);
        return true;
    }

    /**
     * @brief 运行一个 .wasm: 加载 → 实例化 → 调 _start → 拆解
     * @param WasmPath 字节码路径
     * @param Error 失败原因(为空则成功)
     * @return 是否成功
     */
    [[nodiscard]] bool run(const fs::path &WasmPath, std::string &Error) {
        teardownInstance();

        std::ifstream In(WasmPath, std::ios::binary);
        if (!In) {
            Error = "cannot open " + WasmPath.string();
            return false;
        }
        const std::vector<uint8_t> Bytes(std::istreambuf_iterator<char>(In), {});
        if (Bytes.empty()) {
            Error = "empty wasm file";
            return false;
        }

        char ErrorBuf[256] = {};
        Module = wasm_runtime_load(
            const_cast<uint8_t *>(Bytes.data()), static_cast<uint32_t>(Bytes.size()),
            ErrorBuf, sizeof(ErrorBuf));
        if (!Module) {
            Error = ErrorBuf;
            return false;
        }
        Instance = wasm_runtime_instantiate(Module, StackSize, 0, ErrorBuf, sizeof(ErrorBuf));
        if (!Instance) {
            Error = ErrorBuf;
            wasm_runtime_unload(Module);
            Module = nullptr;
            return false;
        }
        ExecEnv = wasm_runtime_create_exec_env(Instance, StackSize);
        if (!ExecEnv) {
            Error = "create exec env failed";
            teardownInstance();
            return false;
        }

        wasm_function_inst_t Start = wasm_runtime_lookup_function(Instance, "_start");
        if (!Start) {
            Error = "export _start not found (Zig 脚本需要 pub fn main)";
            teardownInstance();
            return false;
        }
        if (!wasm_runtime_call_wasm(ExecEnv, Start, 0, nullptr)) {
            const char *Exc = wasm_runtime_get_exception(Instance);
            Error = Exc ? Exc : "wasm trap";
            teardownInstance();
            return false;
        }
        teardownInstance();
        return true;
    }

private:
    void teardownInstance() {
        if (ExecEnv) {
            wasm_runtime_destroy_exec_env(ExecEnv);
            ExecEnv = nullptr;
        }
        if (Instance) {
            wasm_runtime_deinstantiate(Instance);
            Instance = nullptr;
        }
        if (Module) {
            wasm_runtime_unload(Module);
            Module = nullptr;
        }
    }

    WasmHostAbi &Abi;
    bool Initialized = false;
    static constexpr uint32_t StackSize = 64 * 1024;
    wasm_module_t Module = nullptr;
    wasm_module_inst_t Instance = nullptr;
    wasm_exec_env_t ExecEnv = nullptr;
};

} // namespace infra
