#pragma once
// =============================================================================
//  DemoApi.hpp —— 演示用 C++ API(全部经 infra::reflect 注册, 供 WasmHostAbi
//  烘焙成 C ABI 并注入 Zig 脚本)。
//
//  覆盖面(刻意做"复杂"):
//   * 值类型 + 字段 + 构造器重载 + 静态方法        (Vec3)
//   * 有状态计数器                                  (Counter)
//   * 枚举                                          (LogLevel)
//   * 字符串属性/字段、属性对(getter/setter)        (Entity)
//   * 宿主注入对象 + 借用返回 + 可空指针返回        (Engine)
//   * 方法重载 + 默认参数 + 静态方法                (Engine::log / spawn / version)
//   * 容器包装类 + 越界异常(错误通道)              (IntList)
//   * 自由函数模块(数值/字符串)                    (demo_math / demo_str / demo_log)
// =============================================================================

#include <infra/reflect/Reflect.hpp>

#include <cmath>
#include <cstdio>
#include <deque>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// 注: 反射注册唯一入口是 REFL_TYPE(Type, Ns, 选项/条目任意混排):
//   * 命名空间固定第 2 参(纯字符串字面量, 严格可移植);
//   * 选项 tag: MODULE_NAME("demo") / BASE(B) / FN_PARAMS((...));
//   * 条目: CTOR / FIELD / FIELD_BIT / METHOD /
//           PROPERTY / FUNCTION(模块用), 与选项任意顺序混排。

namespace pictor::demo {

// ───────────────────────── Vec3 ─────────────────────────

struct Vec3 {
    float x = 0;
    float y = 0;
    float z = 0;

    Vec3() = default;
    Vec3(float X, float Y, float Z) : x(X), y(Y), z(Z) {}

    static Vec3 origin() { return Vec3{}; }

    Vec3 add(const Vec3 &Other) const { return Vec3{x + Other.x, y + Other.y, z + Other.z}; }
    Vec3 sub(const Vec3 &Other) const { return Vec3{x - Other.x, y - Other.y, z - Other.z}; }
    float dot(const Vec3 &Other) const { return x * Other.x + y * Other.y + z * Other.z; }
    Vec3 cross(const Vec3 &Other) const {
        return Vec3{y * Other.z - z * Other.y, z * Other.x - x * Other.z,
                    x * Other.y - y * Other.x};
    }
    float length() const { return std::sqrt(x * x + y * y + z * z); }
    Vec3 scale(float ScaleValue) const { return Vec3{x * ScaleValue, y * ScaleValue, z * ScaleValue}; }
    Vec3 normalized() const {
        const float Length = length();
        return Length > 0 ? scale(1.0f / Length) : Vec3{};
    }
    bool operator==(const Vec3 &) const = default;

    friend std::ostream &operator<<(std::ostream &Stream, const Vec3 &Value) {
        Stream << "Vec3(" << Value.x << ", " << Value.y << ", " << Value.z << ")";
        return Stream;
    }

    // 注册: 选项(模块)与条目同列表、任意顺序; 构造器形态由 tag 承载
    REFL_TYPE(Vec3, "pictor::demo",
        MODULE_NAME("demo"),
        CTOR(CTOR_PARAMS((float, float, float))),
        CTOR(CTOR_NAME("zero")),
        FIELD(x),
        FIELD(y),
        FIELD(z),
        METHOD(origin),
        METHOD(add),
        METHOD(sub),
        METHOD(dot),
        METHOD(cross),
        METHOD(length),
        METHOD(scale),
        METHOD(normalized))
};

// ───────────────────────── Counter ─────────────────────────

struct Counter {
    int64_t Value = 0;

    Counter() = default;
    explicit Counter(int64_t Init) : Value(Init) {}

    void inc(int64_t Step) { Value += Step; }
    void dec(int64_t Step) { Value -= Step; }
    int64_t get() const { return Value; }
    void reset() { Value = 0; }

    REFL_TYPE(Counter, "pictor::demo",
        MODULE_NAME("demo"),
        CTOR(CTOR_PARAMS((int64_t))),
        METHOD(inc),
        METHOD(dec),
        METHOD(get),
        METHOD(reset))
};

// ───────────────────────── LogLevel 枚举 ─────────────────────────

enum class LogLevel : int64_t { Debug = 0, Info = 1, Warn = 2, Error = 3 };

// 枚举注册(所在命名空间内, Type 写短名)
REFL_ENUM(LogLevel, int64_t, "pictor::demo", "demo", (),
             (Debug, 0), (Info, 1), (Warn, 2), (Error, 3))

// ───────────────────────── Entity ─────────────────────────

class Entity {
public:
    Entity() = default;
    Entity(const std::string &Name, float Health, Vec3 Pos)
        : NameValue(Name), Health(Health), PosValue(Pos) {}

    const std::string &getName() const { return NameValue; }
    void setName(const std::string &Name) { NameValue = Name; }
    float getHealth() const { return Health; }
    void setHealth(float HealthValue) { Health = HealthValue; }
    const Vec3 &getPosition() const { return PosValue; }
    void setPosition(const Vec3 &Pos) { PosValue = Pos; }
    float takeDamage(float Amount) {
        Health -= Amount;
        return Health;
    }
    bool isAlive() const { return Health > 0; }

    REFL_TYPE(Entity, "pictor::demo",
        MODULE_NAME("demo"),
        CTOR(CTOR_PARAMS((const std::string &, float, Vec3))),
        METHOD(getName),
        METHOD(setName),
        METHOD(getHealth),
        METHOD(setHealth),
        METHOD(getPosition),
        METHOD(setPosition),
        METHOD(takeDamage),
        METHOD(isAlive),
        PROPERTY(health, getHealth, setHealth),
        PROPERTY(name, getName, setName))

private:
    std::string NameValue = "unnamed";
    float Health = 100.0f;
    Vec3 PosValue{};
};

// ───────────────────────── Engine(宿主注入) ─────────────────────────

class Engine {
public:
    explicit Engine(const std::string &Name) : NameValue(Name) {}

    const std::string &name() const { return NameValue; }

    // 默认参数: spawn(name, hp=100)
    Entity &spawn(const std::string &Name, float Hp = 100.0f) {
        Entities.emplace_back(Name, Hp, Vec3{});
        return Entities.back();
    }

    // 可空借用返回: 找不到 → nullptr
    Entity *find(const std::string &Name) {
        for (Entity &EntityValue : Entities) {
            if (EntityValue.getName() == Name)
                return &EntityValue;
        }
        return nullptr;
    }

    void tick() {
        for (Entity &EntityValue : Entities)
            EntityValue.takeDamage(1.0f);
    }

    int64_t count() const { return static_cast<int64_t>(Entities.size()); }
    float totalHealth() const {
        float Sum = 0;
        for (const Entity &EntityValue : Entities)
            Sum += EntityValue.getHealth();
        return Sum;
    }
    void killAll() { Entities.clear(); }

    static int64_t version() { return 42; }

    // 重载组: 演示同一方法名多个重载 → Zig 侧 _o2 后缀
    void log(const std::string &Message) {
        std::printf("[engine] %s\n", Message.c_str());
    }
    void log(LogLevel Level, const std::string &Message) {
        static const char *Names[] = {"DEBUG", "INFO", "WARN", "ERROR"};
        const auto Index = static_cast<int64_t>(Level);
        std::printf("[engine:%s] %s\n",
                    Index >= 0 && Index < 4 ? Names[Index] : "?",
                    Message.c_str());
    }
    std::string stats() const {
        std::ostringstream Stream;
        Stream << "entities=" << Entities.size() << " totalHealth=" << totalHealth();
        return Stream.str();
    }

    REFL_TYPE(Engine, "pictor::demo",
        MODULE_NAME("demo"),
        CTOR(CTOR_PARAMS((const std::string &))),
        METHOD(name),
        // 默认参数: 属性挂在方法条目上, 语义属于末参数
        METHOD(spawn, FN_PARAMS((DEFAULT_VALUE(100)))),
        METHOD(find),
        METHOD(tick),
        METHOD(count),
        METHOD(totalHealth),
        METHOD(killAll),
        METHOD(version),
        // 重载组: 语言歧义必须显式给指针(3 参形式, 无属性写 FN_PARAMS())
        METHOD("log",
            static_cast<void (reflect_self::*)(const std::string &)>(&reflect_self::log),
            FN_PARAMS()),
        METHOD("log",
            static_cast<void (reflect_self::*)(LogLevel, const std::string &)>(
                &reflect_self::log),
            FN_PARAMS()),
        METHOD(stats))

private:
    std::string NameValue;
    std::deque<Entity> Entities;   // deque: 借用指针在扩容时保持稳定
};

// ───────────────────────── IntList(容器包装) ─────────────────────────

class IntList {
public:
    IntList() = default;

    void push(int64_t Value) { Data.push_back(Value); }
    int64_t at(int64_t Index) const {
        if (Index < 0 || static_cast<size_t>(Index) >= Data.size()) {
            throw std::out_of_range("IntList index out of range");
        }
        return Data[static_cast<size_t>(Index)];
    }
    int64_t size() const { return static_cast<int64_t>(Data.size()); }
    int64_t sum() const {
        int64_t Sum = 0;
        for (int64_t Value : Data)
            Sum += Value;
        return Sum;
    }
    void clear() { Data.clear(); }

    REFL_TYPE(IntList, "pictor::demo",
        MODULE_NAME("demo"),
        CTOR(),
        METHOD(push),
        METHOD(at),
        METHOD(size),
        METHOD(sum),
        METHOD(clear))

private:
    std::vector<int64_t> Data;
};

// ───────────────────────── 自由函数模块 ─────────────────────────

namespace mathfn {

inline double clamp(double Value, double Lo, double Hi) {
    return Value < Lo ? Lo : (Value > Hi ? Hi : Value);
}

inline double lerp(double A, double B, double T) {
    return A + (B - A) * clamp(T, 0.0, 1.0);
}

inline int64_t factorial(int64_t Value) {
    if (Value < 0)
        throw std::invalid_argument("factorial of negative");
    int64_t Result = 1;
    for (int64_t Index = 2; Index <= Value; ++Index)
        Result *= Index;
    return Result;
}

} // namespace mathfn

namespace strfn {

inline std::string concat(const std::string &A, const std::string &B) {
    return A + B;
}

inline std::string repeat(const std::string &Text, int64_t Count) {
    std::string Out;
    for (int64_t Index = 0; Index < Count; ++Index)
        Out += Text;
    return Out;
}

inline std::string upper(const std::string &Text) {
    std::string Out = Text;
    for (char &Character : Out) {
        if (Character >= 'a' && Character <= 'z')
            Character = static_cast<char>(Character - 'a' + 'A');
    }
    return Out;
}

} // namespace strfn

// 日志模块: 枚举 + 字符串组合参数
inline void logMessage(LogLevel Level, const std::string &Message) {
    static const char *Names[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    const auto Index = static_cast<int64_t>(Level);
    std::printf("[demo_log:%s] %s\n", Index >= 0 && Index < 4 ? Names[Index] : "?", Message.c_str());
}

} // namespace pictor::demo

// ───────────────────────── 消歧演示: 不同命名空间的同名类/同名模块 ─────────────────────────
namespace pictor::other {

// 与 pictor::demo::Vec3 短名相同、命名空间不同 —— 注册表按限定名区分,
// Zig 绑定侧生成 other.Vec3 容器(与 demo.Vec3 互不冲突)。
struct Vec3 {
    float r = 0;   // 极坐标: 径向距离
    float t = 0;   // 极坐标: 角度(弧度)

    Vec3() = default;
    Vec3(float R, float T) : r(R), t(T) {}

    float length() const { return r; }

    REFL_TYPE(Vec3, "pictor::other",
        MODULE_NAME("other"),
        CTOR(CTOR_PARAMS((float, float))),
        FIELD(r),
        FIELD(t),
        METHOD(length))
};

// 与 demo_math 同名的自由函数(注册进 pictor::other::demo_math 模块)
inline double negate(double Value) { return -Value; }

} // namespace pictor::other
