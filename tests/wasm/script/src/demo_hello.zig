// demo_hello.zig —— 模块自由函数 / 字符串往返 / 枚举参数 / 错误通道

const std = @import("std");
const pictor = @import("pictor");

fn print(comptime fmt: []const u8, args: anytype) void {
    var buf: [512]u8 = undefined;
    const s = std.fmt.bufPrint(&buf, fmt, args) catch "fmt-error";
    pictor.log(s);
}

pub fn main() void {
    pictor.log("== demo_hello: free functions / strings / enums / error channel ==");

    // ── 数值模块(demo_math): 反射烘焙的自由函数 ──
    // 注: demo_math 在 pictor::demo 与 pictor::other 中同名(消歧演示) →
    //     短名兼容包装不再生成, 使用命名空间容器全路径。
    const c = pictor.demo.demo_math.clamp(1.5, 0.0, 1.0);
    const l = pictor.demo.demo_math.lerp(0.0, 100.0, 0.25);
    const f = pictor.demo.demo_math.factorial(10);
    print("clamp(1.5,0,1)={d}  lerp(0,100,.25)={d}  10!={d}", .{ c, l, f });

    // 捕获 lambda: 闭包状态在注册期拷贝, 脚本侧直接调用
    const s = pictor.demo.demo_math.scaledBy(4.0);
    print("scaledBy(4)={d}", .{s});

    // 同名模块的另一命名空间实例: pictor::other::demo_math
    const neg = pictor.other.demo_math.negate(5.0);
    print("other.demo_math.negate(5)={d}", .{neg});

    // ── 字符串模块(demo_str): 字符串入参 + 字符串返回(两段式缓冲) ──
    const joined = pictor.fn_demo_str_concat("hello", " wasm");
    const rep = pictor.fn_demo_str_repeat("ab", 3);
    const up = pictor.fn_demo_str_upper("zig script");
    print("concat=[{s}] repeat=[{s}] upper=[{s}]", .{ joined, rep, up });

    // ── 枚举 + 字符串混合参数(枚举经反射烘焙为 Zig enum(i64)) ──
    pictor.fn_demo_log_logMessage(pictor.LogLevel.Info, "hello from enum argument");

    // ── 错误通道: 宿主 C++ 异常不跨边界, 经 pictor_error_copy 取回 ──
    const bad = pictor.demo.demo_math.factorial(-1); // 宿主抛 invalid_argument → 返回 0
    print("factorial(-1)={d}  lastError=[{s}]", .{ bad, pictor.lastError() });

    pictor.log("demo_hello: OK");
}
