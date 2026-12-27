//! 由宿主(WasmRuntime/ZigToolchain)扫描 script/src/ 后生成, 请勿手工修改。
//! 每个 .zig 脚本编译为独立的 wasm32-freestanding 可执行模块,
//! 安装到 <prefix>/bin/<name>.wasm(字节码缓存目录 script/wasm/)。
const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.resolveTargetQuery(.{
        .cpu_arch = .wasm32,
        .os_tag = .freestanding,
    });
    const optimize = b.standardOptimizeOption(.{
        .preferred_optimize_mode = .ReleaseSmall,
    });

    // 宿主反射生成的绑定, 以具名模块暴露(脚本内 @import("pictor"))
    const pictor_mod = b.createModule(.{
        .root_source_file = b.path("binding/pictor.zig"),
        .target = target,
        .optimize = optimize,
    });

    {
        const exe = b.addExecutable(.{
            .name = "demo_engine",
            .root_module = b.createModule(.{
                .root_source_file = b.path("src/demo_engine.zig"),
                .target = target,
                .optimize = optimize,
                .imports = &.{.{ .name = "pictor", .module = pictor_mod }},
            }),
        });
        exe.export_memory = true; // 宿主按 wasm 线性内存读写字符串
        exe.stack_size = 256 * 1024; // 栈优先布局, 决定数据段偏移
        b.installArtifact(exe);
    }
    {
        const exe = b.addExecutable(.{
            .name = "demo_hello",
            .root_module = b.createModule(.{
                .root_source_file = b.path("src/demo_hello.zig"),
                .target = target,
                .optimize = optimize,
                .imports = &.{.{ .name = "pictor", .module = pictor_mod }},
            }),
        });
        exe.export_memory = true; // 宿主按 wasm 线性内存读写字符串
        exe.stack_size = 256 * 1024; // 栈优先布局, 决定数据段偏移
        b.installArtifact(exe);
    }
    {
        const exe = b.addExecutable(.{
            .name = "demo_math",
            .root_module = b.createModule(.{
                .root_source_file = b.path("src/demo_math.zig"),
                .target = target,
                .optimize = optimize,
                .imports = &.{.{ .name = "pictor", .module = pictor_mod }},
            }),
        });
        exe.export_memory = true; // 宿主按 wasm 线性内存读写字符串
        exe.stack_size = 256 * 1024; // 栈优先布局, 决定数据段偏移
        b.installArtifact(exe);
    }
}
