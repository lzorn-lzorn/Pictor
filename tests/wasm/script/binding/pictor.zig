//! Pictor host ABI bindings —— 由 WasmHostAbi::bake() 自动生成, 请勿手工修改。
//! apiId 常量与宿主烘焙顺序严格一致; 每次宿主启动会重写本文件。
const std = @import("std");

// ── 原始 C thunk (wasm import, 模块 env) ──
extern fn pictor_dispatch0(api: u32) i64;
extern fn pictor_dispatch1(api: u32, a0: i64) i64;
extern fn pictor_dispatch2(api: u32, a0: i64, a1: i64) i64;
extern fn pictor_dispatch3(api: u32, a0: i64, a1: i64, a2: i64) i64;
extern fn pictor_dispatch4(api: u32, a0: i64, a1: i64, a2: i64, a3: i64) i64;
extern fn pictor_dispatch5(api: u32, a0: i64, a1: i64, a2: i64, a3: i64, a4: i64) i64;
extern fn pictor_dispatch6(api: u32, a0: i64, a1: i64, a2: i64, a3: i64, a4: i64, a5: i64) i64;
extern fn pictor_dispatch7(api: u32, a0: i64, a1: i64, a2: i64, a3: i64, a4: i64, a5: i64, a6: i64) i64;
extern fn pictor_dispatch8(api: u32, a0: i64, a1: i64, a2: i64, a3: i64, a4: i64, a5: i64, a6: i64, a7: i64) i64;
extern fn pictor_release(h: i64) void;
extern fn pictor_error_copy(buf: i64, cap: i64) i64;
extern fn pictor_log(addr: i64, len: i64) void;

// ── guest 分配器(字符串返回值 / 错误拷贝缓冲; 脚本内可 reset) ──
var backing_buf: [262144]u8 = undefined;
var backing_fba = std.heap.FixedBufferAllocator.init(&backing_buf);
pub fn allocator() std.mem.Allocator { return backing_fba.allocator(); }
pub fn resetAllocator() void { backing_fba.reset(); }

// ── 辅助 ──
pub fn log(s: []const u8) void {
    _ = pictor_log(@as(i64, @intFromPtr(s.ptr)), @as(i64, @intCast(s.len)));
}

pub fn lastError() []const u8 {
    const n0 = pictor_error_copy(0, 0);
    if (n0 >= 0) return "";
    const needed: usize = @intCast(-n0);
    const buf = allocator().alloc(u8, needed) catch return "[oom]";
    const got = pictor_error_copy(@as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
    return buf[0..@intCast(if (got < 0) -got else got)];
}

// ── 命名空间容器树(C++ namespace 退化为 Zig 结构体语义) ──
pub const demo = struct {
    pub const Counter = struct {
        handle: i64,
    
        /// 释放句柄(owned: 析构宿主对象; borrow: 释放保活锚)
        pub fn release(self: *@This()) void {
            if (self.handle != 0) {
                pictor_release(self.handle);
                self.handle = 0;
            }
        }
    
        // Counter_new(arg)
        pub const api_new: u32 = 55;
        pub fn new(p0: i64) @This() {
            return .{ .handle = pictor_dispatch1(api_new, p0) };
        }
    
        // Counter_inc(self, arg)
        pub const api_inc: u32 = 56;
        pub fn inc(self: @This(), p1: i64) void {
            _ = pictor_dispatch2(api_inc, self.handle, p1);
        }
    
        // Counter_dec(self, arg)
        pub const api_dec: u32 = 57;
        pub fn dec(self: @This(), p1: i64) void {
            _ = pictor_dispatch2(api_dec, self.handle, p1);
        }
    
        // Counter_get(self)
        pub const api_get: u32 = 58;
        pub fn get(self: @This()) i64 {
            return pictor_dispatch1(api_get, self.handle);
        }
    
        // Counter_reset(self)
        pub const api_reset: u32 = 59;
        pub fn reset(self: @This()) void {
            _ = pictor_dispatch1(api_reset, self.handle);
        }
    };
    pub const Engine = struct {
        handle: i64,
    
        /// 释放句柄(owned: 析构宿主对象; borrow: 释放保活锚)
        pub fn release(self: *@This()) void {
            if (self.handle != 0) {
                pictor_release(self.handle);
                self.handle = 0;
            }
        }
    
        // Engine_new(str)
        pub const api_new: u32 = 12;
        pub fn new(p0: []const u8) @This() {
            return .{ .handle = pictor_dispatch2(api_new, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len))) };
        }
    
        // Engine_name(self, outbuf)
        pub const api_name: u32 = 13;
        pub fn name(self: @This()) []const u8 {
            const n0 = pictor_dispatch3(api_name, self.handle, 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch3(api_name, self.handle, @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    
        // Engine_spawn(self, str, arg)
        pub const api_spawn: u32 = 14;
        pub fn spawn(self: @This(), p1: []const u8, p2: f32) demo.Entity {
            return .{ .handle = pictor_dispatch4(api_spawn, self.handle, @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len)), @as(i64, @as(u32, @bitCast(p2)))) };
        }
        pub fn spawn_default(self: @This(), p1: []const u8) demo.Entity {
            return spawn(self, p1, 100.000000);
        }
    
        // Engine_find(self, str)
        pub const api_find: u32 = 15;
        pub fn find(self: @This(), p1: []const u8) demo.Entity {
            return .{ .handle = pictor_dispatch3(api_find, self.handle, @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len))) };
        }
    
        // Engine_tick(self)
        pub const api_tick: u32 = 16;
        pub fn tick(self: @This()) void {
            _ = pictor_dispatch1(api_tick, self.handle);
        }
    
        // Engine_count(self)
        pub const api_count: u32 = 17;
        pub fn count(self: @This()) i64 {
            return pictor_dispatch1(api_count, self.handle);
        }
    
        // Engine_totalHealth(self)
        pub const api_totalHealth: u32 = 18;
        pub fn totalHealth(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_totalHealth, self.handle))))));
        }
    
        // Engine_killAll(self)
        pub const api_killAll: u32 = 19;
        pub fn killAll(self: @This()) void {
            _ = pictor_dispatch1(api_killAll, self.handle);
        }
    
        // Engine_version()
        pub const api_version: u32 = 20;
        pub fn version() i64 {
            return pictor_dispatch0(api_version);
        }
    
        // Engine_log(self, str)
        pub const api_log: u32 = 21;
        pub fn log(self: @This(), p1: []const u8) void {
            _ = pictor_dispatch3(api_log, self.handle, @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len)));
        }
    
        // Engine_log_o2(self, arg, str)
        pub const api_log_o2: u32 = 22;
        pub fn log_o2(self: @This(), p1: demo.LogLevel, p2: []const u8) void {
            _ = pictor_dispatch4(api_log_o2, self.handle, @as(i64, @intFromEnum(p1)), @as(i64, @intFromPtr(p2.ptr)), @as(i64, @intCast(p2.len)));
        }
    
        // Engine_stats(self, outbuf)
        pub const api_stats: u32 = 23;
        pub fn stats(self: @This()) []const u8 {
            const n0 = pictor_dispatch3(api_stats, self.handle, 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch3(api_stats, self.handle, @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    };
    pub const Entity = struct {
        handle: i64,
    
        /// 释放句柄(owned: 析构宿主对象; borrow: 释放保活锚)
        pub fn release(self: *@This()) void {
            if (self.handle != 0) {
                pictor_release(self.handle);
                self.handle = 0;
            }
        }
    
        // Entity_new(str, arg, arg)
        pub const api_new: u32 = 24;
        pub fn new(p0: []const u8, p1: f32, p2: demo.Vec3) @This() {
            return .{ .handle = pictor_dispatch4(api_new, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len)), @as(i64, @as(u32, @bitCast(p1))), p2.handle) };
        }
    
        // Entity_getName(self, outbuf)
        pub const api_getName: u32 = 25;
        pub fn getName(self: @This()) []const u8 {
            const n0 = pictor_dispatch3(api_getName, self.handle, 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch3(api_getName, self.handle, @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    
        // Entity_setName(self, str)
        pub const api_setName: u32 = 26;
        pub fn setName(self: @This(), p1: []const u8) void {
            _ = pictor_dispatch3(api_setName, self.handle, @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len)));
        }
    
        // Entity_getHealth(self)
        pub const api_getHealth: u32 = 27;
        pub fn getHealth(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_getHealth, self.handle))))));
        }
    
        // Entity_setHealth(self, arg)
        pub const api_setHealth: u32 = 28;
        pub fn setHealth(self: @This(), p1: f32) void {
            _ = pictor_dispatch2(api_setHealth, self.handle, @as(i64, @as(u32, @bitCast(p1))));
        }
    
        // Entity_getPosition(self)
        pub const api_getPosition: u32 = 29;
        pub fn getPosition(self: @This()) demo.Vec3 {
            return .{ .handle = pictor_dispatch1(api_getPosition, self.handle) };
        }
    
        // Entity_setPosition(self, arg)
        pub const api_setPosition: u32 = 30;
        pub fn setPosition(self: @This(), p1: demo.Vec3) void {
            _ = pictor_dispatch2(api_setPosition, self.handle, p1.handle);
        }
    
        // Entity_takeDamage(self, arg)
        pub const api_takeDamage: u32 = 31;
        pub fn takeDamage(self: @This(), p1: f32) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch2(api_takeDamage, self.handle, @as(i64, @as(u32, @bitCast(p1)))))))));
        }
    
        // Entity_isAlive(self)
        pub const api_isAlive: u32 = 32;
        pub fn isAlive(self: @This()) bool {
            return (pictor_dispatch1(api_isAlive, self.handle) != 0);
        }
    
        // Entity_get_health(self)
        pub const api_get_health: u32 = 33;
        pub fn get_health(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_get_health, self.handle))))));
        }
    
        // Entity_set_health(self, arg)
        pub const api_set_health: u32 = 34;
        pub fn set_health(self: @This(), p1: f32) void {
            _ = pictor_dispatch2(api_set_health, self.handle, @as(i64, @as(u32, @bitCast(p1))));
        }
    
        // Entity_get_name(self, outbuf)
        pub const api_get_name: u32 = 35;
        pub fn get_name(self: @This()) []const u8 {
            const n0 = pictor_dispatch3(api_get_name, self.handle, 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch3(api_get_name, self.handle, @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    
        // Entity_set_name(self, str)
        pub const api_set_name: u32 = 36;
        pub fn set_name(self: @This(), p1: []const u8) void {
            _ = pictor_dispatch3(api_set_name, self.handle, @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len)));
        }
    };
    pub const IntList = struct {
        handle: i64,
    
        /// 释放句柄(owned: 析构宿主对象; borrow: 释放保活锚)
        pub fn release(self: *@This()) void {
            if (self.handle != 0) {
                pictor_release(self.handle);
                self.handle = 0;
            }
        }
    
        // IntList_new()
        pub const api_new: u32 = 6;
        pub fn new() @This() {
            return .{ .handle = pictor_dispatch0(api_new) };
        }
    
        // IntList_push(self, arg)
        pub const api_push: u32 = 7;
        pub fn push(self: @This(), p1: i64) void {
            _ = pictor_dispatch2(api_push, self.handle, p1);
        }
    
        // IntList_at(self, arg)
        pub const api_at: u32 = 8;
        pub fn at(self: @This(), p1: i64) i64 {
            return pictor_dispatch2(api_at, self.handle, p1);
        }
    
        // IntList_size(self)
        pub const api_size: u32 = 9;
        pub fn size(self: @This()) i64 {
            return pictor_dispatch1(api_size, self.handle);
        }
    
        // IntList_sum(self)
        pub const api_sum: u32 = 10;
        pub fn sum(self: @This()) i64 {
            return pictor_dispatch1(api_sum, self.handle);
        }
    
        // IntList_clear(self)
        pub const api_clear: u32 = 11;
        pub fn clear(self: @This()) void {
            _ = pictor_dispatch1(api_clear, self.handle);
        }
    };
    pub const LogLevel = enum(i64) {
        Debug = 0,
        Info = 1,
        Warn = 2,
        Error = 3,
    };
    pub const Vec3 = struct {
        handle: i64,
    
        /// 释放句柄(owned: 析构宿主对象; borrow: 释放保活锚)
        pub fn release(self: *@This()) void {
            if (self.handle != 0) {
                pictor_release(self.handle);
                self.handle = 0;
            }
        }
    
        // Vec3_new(arg, arg, arg)
        pub const api_new: u32 = 37;
        pub fn new(p0: f32, p1: f32, p2: f32) @This() {
            return .{ .handle = pictor_dispatch3(api_new, @as(i64, @as(u32, @bitCast(p0))), @as(i64, @as(u32, @bitCast(p1))), @as(i64, @as(u32, @bitCast(p2)))) };
        }
    
        // Vec3_new_zero()
        pub const api_new_zero: u32 = 38;
        pub fn new_zero() @This() {
            return .{ .handle = pictor_dispatch0(api_new_zero) };
        }
    
        // Vec3_origin()
        pub const api_origin: u32 = 39;
        pub fn origin() @This() {
            return .{ .handle = pictor_dispatch0(api_origin) };
        }
    
        // Vec3_add(self, arg)
        pub const api_add: u32 = 40;
        pub fn add(self: @This(), p1: @This()) @This() {
            return .{ .handle = pictor_dispatch2(api_add, self.handle, p1.handle) };
        }
    
        // Vec3_sub(self, arg)
        pub const api_sub: u32 = 41;
        pub fn sub(self: @This(), p1: @This()) @This() {
            return .{ .handle = pictor_dispatch2(api_sub, self.handle, p1.handle) };
        }
    
        // Vec3_dot(self, arg)
        pub const api_dot: u32 = 42;
        pub fn dot(self: @This(), p1: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch2(api_dot, self.handle, p1.handle))))));
        }
    
        // Vec3_cross(self, arg)
        pub const api_cross: u32 = 43;
        pub fn cross(self: @This(), p1: @This()) @This() {
            return .{ .handle = pictor_dispatch2(api_cross, self.handle, p1.handle) };
        }
    
        // Vec3_length(self)
        pub const api_length: u32 = 44;
        pub fn length(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_length, self.handle))))));
        }
    
        // Vec3_scale(self, arg)
        pub const api_scale: u32 = 45;
        pub fn scale(self: @This(), p1: f32) @This() {
            return .{ .handle = pictor_dispatch2(api_scale, self.handle, @as(i64, @as(u32, @bitCast(p1)))) };
        }
    
        // Vec3_normalized(self)
        pub const api_normalized: u32 = 46;
        pub fn normalized(self: @This()) @This() {
            return .{ .handle = pictor_dispatch1(api_normalized, self.handle) };
        }
    
        // field read: Vec3.x
        pub const api_x: u32 = 47;
        pub fn x(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_x, self.handle))))));
        }
    
        // field write: Vec3.x
        pub const api_setX: u32 = 48;
        pub fn setX(self: @This(), p1: f32) void {
            _ = pictor_dispatch2(api_setX, self.handle, @as(i64, @as(u32, @bitCast(p1))));
        }
    
        // field read: Vec3.y
        pub const api_y: u32 = 49;
        pub fn y(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_y, self.handle))))));
        }
    
        // field write: Vec3.y
        pub const api_setY: u32 = 50;
        pub fn setY(self: @This(), p1: f32) void {
            _ = pictor_dispatch2(api_setY, self.handle, @as(i64, @as(u32, @bitCast(p1))));
        }
    
        // field read: Vec3.z
        pub const api_z: u32 = 51;
        pub fn z(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_z, self.handle))))));
        }
    
        // field write: Vec3.z
        pub const api_setZ: u32 = 52;
        pub fn setZ(self: @This(), p1: f32) void {
            _ = pictor_dispatch2(api_setZ, self.handle, @as(i64, @as(u32, @bitCast(p1))));
        }
    
        // operator== (TypeOps::Equals 自动桥接, 无需注册条目)
        pub const api_eq: u32 = 53;
        pub fn eq(self: @This(), p1: @This()) bool {
            return (pictor_dispatch2(api_eq, self.handle, p1.handle) != 0);
        }
    
        // operator<< / to_string (TypeOps::ToString 自动桥接, 无需注册条目)
        pub const api_toString: u32 = 54;
        pub fn toString(self: @This()) []const u8 {
            const n0 = pictor_dispatch3(api_toString, self.handle, 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch3(api_toString, self.handle, @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    };
    pub const demo_log = struct {
    
        // fn_demo_log_logMessage(arg, str)
        pub const api_logMessage: u32 = 67;
        pub fn logMessage(p0: demo.LogLevel, p1: []const u8) void {
            _ = pictor_dispatch3(api_logMessage, @as(i64, @intFromEnum(p0)), @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len)));
        }
    };
    pub const demo_math = struct {
    
        // fn_demo_math_clamp(arg, arg, arg)
        pub const api_clamp: u32 = 60;
        pub fn clamp(p0: f64, p1: f64, p2: f64) f64 {
            return @bitCast(pictor_dispatch3(api_clamp, @bitCast(p0), @bitCast(p1), @bitCast(p2)));
        }
    
        // fn_demo_math_lerp(arg, arg, arg)
        pub const api_lerp: u32 = 61;
        pub fn lerp(p0: f64, p1: f64, p2: f64) f64 {
            return @bitCast(pictor_dispatch3(api_lerp, @bitCast(p0), @bitCast(p1), @bitCast(p2)));
        }
    
        // fn_demo_math_factorial(arg)
        pub const api_factorial: u32 = 62;
        pub fn factorial(p0: i64) i64 {
            return pictor_dispatch1(api_factorial, p0);
        }
    
        // fn_demo_math_scaledBy(arg)
        pub const api_scaledBy: u32 = 63;
        pub fn scaledBy(p0: f64) f64 {
            return @bitCast(pictor_dispatch1(api_scaledBy, @bitCast(p0)));
        }
    };
    pub const demo_str = struct {
    
        // fn_demo_str_concat(str, str, outbuf)
        pub const api_concat: u32 = 64;
        pub fn concat(p0: []const u8, p1: []const u8) []const u8 {
            const n0 = pictor_dispatch6(api_concat, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len)), @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len)), 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch6(api_concat, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len)), @as(i64, @intFromPtr(p1.ptr)), @as(i64, @intCast(p1.len)), @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    
        // fn_demo_str_repeat(str, arg, outbuf)
        pub const api_repeat: u32 = 65;
        pub fn repeat(p0: []const u8, p1: i64) []const u8 {
            const n0 = pictor_dispatch5(api_repeat, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len)), p1, 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch5(api_repeat, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len)), p1, @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    
        // fn_demo_str_upper(str, outbuf)
        pub const api_upper: u32 = 66;
        pub fn upper(p0: []const u8) []const u8 {
            const n0 = pictor_dispatch4(api_upper, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len)), 0, 0);
            if (n0 >= 0) return "";
            const needed: usize = @intCast(-n0);
            const buf = allocator().alloc(u8, needed) catch @panic("pictor: allocator exhausted");
            const got = pictor_dispatch4(api_upper, @as(i64, @intFromPtr(p0.ptr)), @as(i64, @intCast(p0.len)), @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));
            return buf[0..@intCast(if (got < 0) -got else got)];
        }
    };
};
pub const other = struct {
    pub const Vec3 = struct {
        handle: i64,
    
        /// 释放句柄(owned: 析构宿主对象; borrow: 释放保活锚)
        pub fn release(self: *@This()) void {
            if (self.handle != 0) {
                pictor_release(self.handle);
                self.handle = 0;
            }
        }
    
        // Vec3_new(arg, arg)
        pub const api_new: u32 = 0;
        pub fn new(p0: f32, p1: f32) @This() {
            return .{ .handle = pictor_dispatch2(api_new, @as(i64, @as(u32, @bitCast(p0))), @as(i64, @as(u32, @bitCast(p1)))) };
        }
    
        // Vec3_length(self)
        pub const api_length: u32 = 1;
        pub fn length(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_length, self.handle))))));
        }
    
        // field read: Vec3.r
        pub const api_r: u32 = 2;
        pub fn r(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_r, self.handle))))));
        }
    
        // field write: Vec3.r
        pub const api_setR: u32 = 3;
        pub fn setR(self: @This(), p1: f32) void {
            _ = pictor_dispatch2(api_setR, self.handle, @as(i64, @as(u32, @bitCast(p1))));
        }
    
        // field read: Vec3.t
        pub const api_t: u32 = 4;
        pub fn t(self: @This()) f32 {
            return @bitCast(@as(u32, @truncate(@as(u64, @bitCast(pictor_dispatch1(api_t, self.handle))))));
        }
    
        // field write: Vec3.t
        pub const api_setT: u32 = 5;
        pub fn setT(self: @This(), p1: f32) void {
            _ = pictor_dispatch2(api_setT, self.handle, @as(i64, @as(u32, @bitCast(p1))));
        }
    };
    pub const demo_math = struct {
    
        // fn_demo_math_negate(arg)
        pub const api_negate: u32 = 68;
        pub fn negate(p0: f64) f64 {
            return @bitCast(pictor_dispatch1(api_negate, @bitCast(p0)));
        }
    };
};

// ── 唯一短名兼容层: 短名全局唯一时生成别名与旧式包装函数 ──
pub const IntList = demo.IntList;
pub const Engine = demo.Engine;
pub const LogLevel = demo.LogLevel;
pub const Entity = demo.Entity;
pub const Counter = demo.Counter;

pub fn IntList_new() IntList {
    return demo.IntList.new();
}
pub fn IntList_push(self: IntList, p1: i64) void {
    _ = demo.IntList.push(self, p1);
}
pub fn IntList_at(self: IntList, p1: i64) i64 {
    return demo.IntList.at(self, p1);
}
pub fn IntList_size(self: IntList) i64 {
    return demo.IntList.size(self);
}
pub fn IntList_sum(self: IntList) i64 {
    return demo.IntList.sum(self);
}
pub fn IntList_clear(self: IntList) void {
    _ = demo.IntList.clear(self);
}
pub fn Engine_new(p0: []const u8) Engine {
    return demo.Engine.new(p0);
}
pub fn Engine_name(self: Engine) []const u8 {
    return demo.Engine.name(self);
}
pub fn Engine_spawn(self: Engine, p1: []const u8, p2: f32) Entity {
    return demo.Engine.spawn(self, p1, p2);
}
pub fn Engine_spawn_default(self: Engine, p1: []const u8) Entity {
    return Engine_spawn(self, p1, 100.000000);
}
pub fn Engine_find(self: Engine, p1: []const u8) Entity {
    return demo.Engine.find(self, p1);
}
pub fn Engine_tick(self: Engine) void {
    _ = demo.Engine.tick(self);
}
pub fn Engine_count(self: Engine) i64 {
    return demo.Engine.count(self);
}
pub fn Engine_totalHealth(self: Engine) f32 {
    return demo.Engine.totalHealth(self);
}
pub fn Engine_killAll(self: Engine) void {
    _ = demo.Engine.killAll(self);
}
pub fn Engine_version() i64 {
    return demo.Engine.version();
}
pub fn Engine_log(self: Engine, p1: []const u8) void {
    _ = demo.Engine.log(self, p1);
}
pub fn Engine_log_o2(self: Engine, p1: LogLevel, p2: []const u8) void {
    _ = demo.Engine.log_o2(self, p1, p2);
}
pub fn Engine_stats(self: Engine) []const u8 {
    return demo.Engine.stats(self);
}
pub fn Entity_new(p0: []const u8, p1: f32, p2: demo.Vec3) Entity {
    return demo.Entity.new(p0, p1, p2);
}
pub fn Entity_getName(self: Entity) []const u8 {
    return demo.Entity.getName(self);
}
pub fn Entity_setName(self: Entity, p1: []const u8) void {
    _ = demo.Entity.setName(self, p1);
}
pub fn Entity_getHealth(self: Entity) f32 {
    return demo.Entity.getHealth(self);
}
pub fn Entity_setHealth(self: Entity, p1: f32) void {
    _ = demo.Entity.setHealth(self, p1);
}
pub fn Entity_getPosition(self: Entity) demo.Vec3 {
    return demo.Entity.getPosition(self);
}
pub fn Entity_setPosition(self: Entity, p1: demo.Vec3) void {
    _ = demo.Entity.setPosition(self, p1);
}
pub fn Entity_takeDamage(self: Entity, p1: f32) f32 {
    return demo.Entity.takeDamage(self, p1);
}
pub fn Entity_isAlive(self: Entity) bool {
    return demo.Entity.isAlive(self);
}
pub fn Entity_get_health(self: Entity) f32 {
    return demo.Entity.get_health(self);
}
pub fn Entity_set_health(self: Entity, p1: f32) void {
    _ = demo.Entity.set_health(self, p1);
}
pub fn Entity_get_name(self: Entity) []const u8 {
    return demo.Entity.get_name(self);
}
pub fn Entity_set_name(self: Entity, p1: []const u8) void {
    _ = demo.Entity.set_name(self, p1);
}
pub fn Counter_new(p0: i64) Counter {
    return demo.Counter.new(p0);
}
pub fn Counter_inc(self: Counter, p1: i64) void {
    _ = demo.Counter.inc(self, p1);
}
pub fn Counter_dec(self: Counter, p1: i64) void {
    _ = demo.Counter.dec(self, p1);
}
pub fn Counter_get(self: Counter) i64 {
    return demo.Counter.get(self);
}
pub fn Counter_reset(self: Counter) void {
    _ = demo.Counter.reset(self);
}
pub fn fn_demo_str_concat(p0: []const u8, p1: []const u8) []const u8 {
    return demo.demo_str.concat(p0, p1);
}
pub fn fn_demo_str_repeat(p0: []const u8, p1: i64) []const u8 {
    return demo.demo_str.repeat(p0, p1);
}
pub fn fn_demo_str_upper(p0: []const u8) []const u8 {
    return demo.demo_str.upper(p0);
}
pub fn fn_demo_log_logMessage(p0: LogLevel, p1: []const u8) void {
    _ = demo.demo_log.logMessage(p0, p1);
}

// ── 宿主注入对象 ──
// host-injected object: pictor::demo::Engine
pub const api_engine: u32 = 69;
pub fn engine() demo.Engine {
    return .{ .handle = pictor_dispatch0(api_engine) };
}

