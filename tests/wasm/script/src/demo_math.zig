// demo_math.zig —— 值类型 Vec3 全方法 / 字段读写 / 静态方法 / 命名构造器 / Counter
// 注: Vec3 在 pictor::demo 与 pictor::other 中同名 → 绑定侧生成 demo.Vec3 与
//     other.Vec3 两个命名空间容器(短名歧义时无兼容别名, 必须用全路径)。

const std = @import("std");
const pictor = @import("pictor");

fn print(comptime fmt: []const u8, args: anytype) void {
    var buf: [512]u8 = undefined;
    const s = std.fmt.bufPrint(&buf, fmt, args) catch "fmt-error";
    pictor.log(s);
}

pub fn main() void {
    pictor.log("== demo_math: Vec3 value type + fields + Counter ==");

    // ── 构造器 + 值语义方法(方法在类型容器内, 方法调用语法) ──
    var a = pictor.demo.Vec3.new(1.0, 2.0, 3.0);
    defer a.release();
    var b = pictor.demo.Vec3.new(4.0, 5.0, 6.0);
    defer b.release();

    var s = a.add(b);
    defer s.release();
    print("a+b = ({d},{d},{d})", .{ s.x(), s.y(), s.z() });

    const d = a.dot(b);
    var cr = a.cross(b);
    defer cr.release();
    print("dot={d}  cross=({d},{d},{d})", .{ d, cr.x(), cr.y(), cr.z() });

    const len = b.length();
    var n = b.normalized();
    defer n.release();
    print("|b|={d}  normalized(b).x={d}", .{ len, n.x() });

    // ── 静态方法 + 字段写入 ──
    var o = pictor.demo.Vec3.origin();
    defer o.release();
    o.setX(7.5);
    o.setY(8.5);
    o.setZ(9.5);
    print("origin moved to ({d},{d},{d})", .{ o.x(), o.y(), o.z() });

    // ── 命名构造器(zero) ──
    var z = pictor.demo.Vec3.new_zero();
    defer z.release();
    print("zero |v|={d}", .{z.length()});

    // ── TypeOps 自动桥接: operator== / operator<< 无需注册条目 ──
    print("a.toString(): [{s}]", .{a.toString()});
    print("a==b: {any}  a==a: {any}", .{ a.eq(b), a.eq(a) });

    // ── 另一命名空间下的同名 Vec3(极坐标): 与 demo.Vec3 互不干扰 ──
    var p = pictor.other.Vec3.new(3.0, 0.5);
    defer p.release();
    print("other.Vec3 r={d} t={d} length={d}", .{ p.r(), p.t(), p.length() });

    // ── 有状态计数器(短名唯一 → 兼容别名/旧式包装函数照旧可用) ──
    var cnt = pictor.Counter_new(100);
    defer cnt.release();
    pictor.Counter_inc(cnt, 5);
    pictor.Counter_inc(cnt, 5);
    pictor.Counter_dec(cnt, 3);
    print("counter={d}", .{pictor.Counter_get(cnt)});
    pictor.Counter_reset(cnt);
    print("counter after reset={d}", .{pictor.Counter_get(cnt)});

    pictor.log("demo_math: OK");
}
