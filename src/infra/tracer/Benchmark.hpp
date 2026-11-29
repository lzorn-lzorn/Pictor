/**
 * @file Benchmark.hpp
 *
 * @brief C++23 单头文件 benchmark / 性能分析工具。
 *
 * @notice 整个库只由这一个头文件组成，仅依赖 C++ 标准库（C++23）。提供三种互补的模式：
 *   - 迭代基准：注册一个 void() 函数，多轮增长自动校准迭代次数，统计
 *     min/max/median/stddev 与百分位（p90/p95/p99），支持重复轮（repetitions）聚合，
 *     序列化为 JSON；
 *   - 按帧分析：RAII 计时器记录某段代码的耗时与每帧调用次数（支持打桩 mark、
 *     暂停/恢复 pause/resume），聚合统计写入 JSON；
 *   - Chrome Trace：测量记录可导出 chrome://tracing / Perfetto 可视化格式
 *     （带真实线程 id，事件按时间排序）。
 *   内置编译器屏障（doNotOptimize / clobberMemory）防止被测代码被优化器消除；
 *   提供单线程 BenchmarkManager 与线程安全 ThreadSafeBenchmarkManager 两个独立单例；
 *   支持时间单位切换（默认 ms）、单次测量输出槽（sink）；附带 BENCHMARK_MAIN 命令行入口。
 *   所有 JSON 输出统一由 JsonWriter 模块生成。
 *
 * @code
 *   #include "Benchmark.hpp"
 *   #include <cmath>
 *
 *   static void benchmarkSqrt()
 *   {
 *       double Sum = 0.0;
 *       for (int I = 0; I < 1000; ++I) {
 *           Sum += std::sqrt(static_cast<double>(I));
 *       }
 *       Bm::doNotOptimize(Sum); // 防止整段被优化器消除
 *   }
 *   BENCHMARK(benchmarkSqrt);
 *   BENCHMARK_MAIN(); // 生成 main：--filter=*sqrt* --list --out=r.json --repetitions=3
 * @endcode
 *
 * @code
 *   #include "Benchmark.hpp"
 *
 *   int main()
 *   {
 *       Bm::BenchmarkOptions Options;
 *       Options.TimeUnit = Bm::ETimeUnit::Millisecond; // 默认
 *       Options.Repetitions = 3;                       // 重复轮聚合
 *       return Bm::runAll("result.json", Options);
 *   }
 * @endcode
 */

#ifndef BM_BENCHMARK_HPP
#define BM_BENCHMARK_HPP

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

// ---------------------------------------------------------------------------
// 本头文件保持"单头文件、仅依赖 C++ 标准库"的自包含契约, 因此自行检测异常支持:
// 关闭异常(-fno-exceptions)时 throw 退化为 std::terminate, try/catch 经宏兼容
// (try 体照常执行, catch 体成为死代码但仍参与编译)。与 infra/common/Exception.hpp
// 的 PICTOR_TRY/PICTOR_CATCH 同构, 此处不复用是为了不引入项目内头文件。
// ---------------------------------------------------------------------------
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#  define BM_HAS_EXCEPTIONS 1
#  define BM_TRY try
#  define BM_CATCH(EVar) catch (const std::exception &EVar)
#  define BM_CATCH_ALL catch (...)
#  define BM_RETHROW throw
#else
#  define BM_HAS_EXCEPTIONS 0
#  define BM_TRY if (true)
#  define BM_CATCH(EVar) if (std::exception EVar; false)
#  define BM_CATCH_ALL if (false)
#  define BM_RETHROW std::terminate()
#endif

namespace Bm{

// @brief 语义不可恢复的错误统一出口: 有异常抛 std::runtime_error, 无异常 terminate。
[[noreturn]] inline void throwBenchmarkError(const std::string &Msg) {
#if BM_HAS_EXCEPTIONS
    throw std::runtime_error(Msg);
#else
    (void)Msg;
    std::terminate();
#endif
}

// @brief 测量用单调时钟。
// @notice 刻意不用 high_resolution_clock：它在 libstdc++ 上是 system_clock 的别名，
//         会随 NTP 校时回跳，导致负耗时。steady_clock 保证单调。
using Clock = std::chrono::steady_clock;

// @brief trace 时间戳用墙上时钟（与系统日志/其它 trace 对齐）。
using WallClock = std::chrono::system_clock;

// ---- 死代码消除防护 ----------------------------------------------------------

/**
 * @brief 阻止编译器把 Value 相关的计算整体优化掉。
 * @param Value 需要"使用"的值。
 * @notice 用法：在基准函数末尾 doNotOptimize(计算结果)。
 */
template<typename T>
inline void doNotOptimize(const T &Value) {
#if defined(_MSC_VER)
    _ReadWriteBarrier();
    (void)*reinterpret_cast<const volatile char *>(&Value);
    _ReadWriteBarrier();
#else
    asm volatile("" : : "g"(Value) : "memory");
#endif
}

/**
 * @brief 编译器全屏障：使编译器认为所有内存都可能被读写。
 * @notice 基准测量循环内每次迭代调用一次，防止整段循环被折叠。
 */
inline void clobberMemory() {
#if defined(_MSC_VER)
    _ReadWriteBarrier();
#else
    asm volatile("" : : : "memory");
#endif
}

/**
 * @brief 序列化到 JSON 时使用的时长单位。
 * @notice 时长始终在内部以纳秒累计，仅在输出时换算。
 */
enum class ETimeUnit {
    Hour,
    Minute,
    Second,
    Millisecond,
    Microsecond,
    Nanosecond,
};

namespace Detail{

/**
 * @brief 返回时间单位的名称。
 * @param Unit 时间单位。
 * @return 单位名称字符串。
 */
inline constexpr const char *getTimeUnitName(ETimeUnit Unit) {
    switch (Unit) {
        case ETimeUnit::Hour:
            return "hour";
        case ETimeUnit::Minute:
            return "min";
        case ETimeUnit::Second:
            return "second";
        case ETimeUnit::Millisecond:
            return "ms";
        case ETimeUnit::Microsecond:
            return "us";
        case ETimeUnit::Nanosecond:
            return "ns";
    }
    return "ms";
}

/**
 * @brief 返回一个单位包含的纳秒数。
 * @param Unit 时间单位。
 * @return 该单位包含的纳秒数。
 */
inline constexpr double getNanosecondsPerUnit(ETimeUnit Unit) {
    switch (Unit) {
        case ETimeUnit::Hour:
            return 3.6e12;
        case ETimeUnit::Minute:
            return 6.0e10;
        case ETimeUnit::Second:
            return 1.0e9;
        case ETimeUnit::Millisecond:
            return 1.0e6;
        case ETimeUnit::Microsecond:
            return 1.0e3;
        case ETimeUnit::Nanosecond:
            return 1.0;
    }
    return 1.0e6;
}

/**
 * @brief 将纳秒换算为目标单位。
 * @param Nanoseconds 纳秒值。
 * @param Unit 目标单位。
 * @return 换算后的值。
 */
inline double convertNanoseconds(std::int64_t Nanoseconds, ETimeUnit Unit) {
    return static_cast<double>(Nanoseconds) / getNanosecondsPerUnit(Unit);
}

/**
 * @brief 将纳秒换算为目标单位。
 * @param Nanoseconds 纳秒值。
 * @param Unit 目标单位。
 * @return 换算后的值。
 */
inline double convertNanoseconds(double Nanoseconds, ETimeUnit Unit) {
    return Nanoseconds / getNanosecondsPerUnit(Unit);
}

/**
 * @brief 以固定精度格式化浮点数并去除末尾多余的 0。
 * @param Value 待格式化的值。
 * @return 格式化后的字符串；非有限值返回 "null"（合法 JSON 字面量）。
 * @notice 基于 std::to_chars：无 locale 依赖，速度远快于 iostream。
 */
inline std::string formatDouble(double Value) {
    if (!std::isfinite(Value)) {
        return "null";
    }

    char Buffer[384];
    const auto [Ptr, Ec] =
        std::to_chars(Buffer, Buffer + sizeof(Buffer), Value, std::chars_format::fixed, 9);
    if (Ec != std::errc()) {
        return "0";
    }

    std::string Text(Buffer, static_cast<std::size_t>(Ptr - Buffer));

    if (Text.find('.') != std::string::npos) {
        while (!Text.empty() && Text.back() == '0') {
            Text.pop_back();
        }
        if (!Text.empty() && Text.back() == '.') {
            Text.pop_back();
        }
    }
    if (Text == "-0") {
        Text = "0";
    }
    return Text;
}

/**
 * @brief 将纳秒按目标单位格式化。
 * @param Nanoseconds 纳秒值。
 * @param Unit 目标单位。
 * @return 格式化后的字符串。
 */
inline std::string formatNanoseconds(std::int64_t Nanoseconds, ETimeUnit Unit) {
    return formatDouble(convertNanoseconds(Nanoseconds, Unit));
}

/**
 * @brief 将纳秒按目标单位格式化。
 * @param Nanoseconds 纳秒值。
 * @param Unit 目标单位。
 * @return 格式化后的字符串。
 */
inline std::string formatNanoseconds(double Nanoseconds, ETimeUnit Unit) {
    return formatDouble(convertNanoseconds(Nanoseconds, Unit));
}

/**
 * @brief 最小化的 JSON 字符串转义。
 * @param Value 待转义的字符串。
 * @return 转义后的字符串。
 * @notice UTF-8 字节原样透传（JSON 允许），控制字符转义为 \\u00XX。
 */
inline std::string escapeJson(std::string_view Value) {
    std::string Result;
    Result.reserve(Value.size());

    for (char Character: Value) {
        switch (Character) {
            case '"':
                Result += "\\\"";
                break;
            case '\\':
                Result += "\\\\";
                break;
            case '\b':
                Result += "\\b";
                break;
            case '\f':
                Result += "\\f";
                break;
            case '\n':
                Result += "\\n";
                break;
            case '\r':
                Result += "\\r";
                break;
            case '\t':
                Result += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(Character) < 0x20) {
                    char HexBuffer[8];
                    std::snprintf(HexBuffer, sizeof(HexBuffer), "\\u%04x",
                                  static_cast<unsigned>(static_cast<unsigned char>(Character)));
                    Result += HexBuffer;
                }
                else {
                    Result += Character;
                }
        }
    }

    return Result;
}

/**
 * @brief 极简的 JSON 写出器，支持缩进。
 * @notice 采用“尾随逗号 + 关闭容器时去除”策略，稳定生成合法 JSON；
 *         非有限浮点数自动写成 null。所有输出模块共享它。
 */
class JsonWriter {
public:
    /**
     * @brief 构造。
     * @param Pretty 是否缩进美化。
     * @param IndentSize 每层缩进空格数。
     */
    explicit JsonWriter(bool Pretty = true, int IndentSize = 2)
        : Pretty(Pretty),
          IndentSize(IndentSize) {
        Out.reserve(1024);
    }

    void beginObject() {
        writeValueStart();
        Out += '{';
        Stack.push_back(Frame());
    }

    void endObject() {
        endContainer('}');
    }

    void beginArray() {
        writeValueStart();
        Out += '[';
        Stack.push_back(Frame());
    }

    void endArray() {
        endContainer(']');
    }

    void writeKey(std::string_view Key) {
        writeNewlineAndIndent();
        Out      += '"' + escapeJson(Key) + "\": ";
        AfterKey = true;
    }

    void writeString(std::string_view Value) {
        writeValueStart();
        Out += '"' + escapeJson(Value) + '"';
        writeValueEnd();
    }

    void writeInt(std::int64_t Value) {
        writeValueStart();
        char Buffer[32];
        const auto [Ptr, Ec] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Value);
        Out.append(Buffer, static_cast<std::size_t>(Ec == std::errc() ? Ptr - Buffer : 0));
        writeValueEnd();
    }

    void writeUInt(std::uint64_t Value) {
        writeValueStart();
        char Buffer[32];
        const auto [Ptr, Ec] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Value);
        Out.append(Buffer, static_cast<std::size_t>(Ec == std::errc() ? Ptr - Buffer : 0));
        writeValueEnd();
    }

    void writeDouble(double Value) {
        if (!std::isfinite(Value)) {
            writeNull();
            return;
        }
        writeValueStart();
        Out += formatDouble(Value);
        writeValueEnd();
    }

    void writeBool(bool Value) {
        writeValueStart();
        Out += Value ? "true" : "false";
        writeValueEnd();
    }

    void writeNull() {
        writeValueStart();
        Out += "null";
        writeValueEnd();
    }

    void writeRaw(std::string_view Raw) {
        writeValueStart();
        Out += Raw;
        writeValueEnd();
    }

    /**
     * @brief 返回生成的 JSON 字符串。
     * @return JSON 字符串副本。
     */
    [[nodiscard]] std::string toString() const {
        return Out;
    }

    /**
     * @brief 返回当前输出长度。
     * @return 字节数。
     */
    [[nodiscard]] std::size_t size() const {
        return Out.size();
    }

private:
    struct Frame {
        bool HasElement      = false;
        std::size_t CommaPos = 0;
    };

    /**
     * @brief 值写入前的准备：处理缩进并标记当前容器已有元素。
     */
    void writeValueStart() {
        if (!AfterKey) {
            writeNewlineAndIndent();
        }
        AfterKey = false;

        if (!Stack.empty()) {
            Stack.back().HasElement = true;
        }
    }

    /**
     * @brief 值写入后追加尾随逗号并记录其位置。
     */
    void writeValueEnd() {
        if (!Stack.empty()) {
            Out                   += ',';
            Stack.back().CommaPos = Out.size() - 1;
        }
    }

    /**
     * @brief 结束容器：去除最后一个尾随逗号后写入闭合符。
     * @param Closing 闭合字符('}' 或 ']')。
     */
    void endContainer(char Closing) {
        if (!Stack.empty() && Stack.back().HasElement) {
            Out.erase(Stack.back().CommaPos, 1);
        }
        Stack.pop_back();
        writeNewlineAndIndent();
        Out += Closing;

        if (!Stack.empty()) {
            writeValueEnd();
        }
    }

    /**
     * @brief 写出换行与缩进。
     */
    void writeNewlineAndIndent() {
        if (Pretty && !Out.empty()) {
            Out += '\n';
            Out.append(static_cast<std::size_t>(Stack.size() * IndentSize), ' ');
        }
    }

    std::string Out;
    std::vector<Frame> Stack;
    bool Pretty;
    int IndentSize;
    bool AfterKey = false;
};

/**
 * @brief 返回当前时间点。
 * @return 当前 Clock::time_point。
 */
inline Clock::time_point getTimePoint() {
    return Clock::now();
}

/**
 * @brief 返回某墙上时间点自 epoch 起的纳秒数。
 * @param Time 时间点。
 * @return epoch 纳秒数。
 */
inline std::int64_t getEpochNanoseconds(WallClock::time_point Time) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Time.time_since_epoch()).count();
}

/**
 * @brief 计算两个单调时间点之间的纳秒数。
 * @param Start 起始时间点。
 * @param End 结束时间点。
 * @return 两者之间的纳秒数。
 */
inline std::int64_t getNanosecondsBetween(Clock::time_point Start, Clock::time_point End) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(End - Start).count();
}

/**
 * @brief 当前线程的稳定标识（trace 的 tid 用）。
 * @return 线程 id 的哈希值。
 */
inline std::uint64_t currentThreadId() {
    return static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
}

/**
 * @brief 通配符匹配（支持 '*' 与 '?'），用于基准名过滤。
 * @param Pattern 模式。
 * @param Text 待匹配文本。
 * @return 是否匹配。
 */
inline bool wildcardMatch(std::string_view Pattern, std::string_view Text) {
    std::size_t P       = 0;
    std::size_t T       = 0;
    std::size_t StarPos = std::string_view::npos;
    std::size_t MatchPos = 0;

    while (T < Text.size()) {
        if (P < Pattern.size() && (Pattern[P] == '?' || Pattern[P] == Text[T])) {
            ++P;
            ++T;
        }
        else if (P < Pattern.size() && Pattern[P] == '*') {
            StarPos = P++;
            MatchPos = T;
        }
        else if (StarPos != std::string_view::npos) {
            P = StarPos + 1;
            T = ++MatchPos;
        }
        else {
            return false;
        }
    }

    while (P < Pattern.size() && Pattern[P] == '*') {
        ++P;
    }
    return P == Pattern.size();
}

/**
 * @brief Welford 在线均值与方差累计器。
 * @notice 单遍、数值稳定，避免 E[x²]−E[x]² 的灾难性抵消。
 */
struct OnlineStats {
    std::uint64_t Count = 0;
    double Mean         = 0.0;
    double M2           = 0.0;

    /**
     * @brief 追加一个样本。
     * @param Value 样本值。
     */
    void add(double Value) {
        ++Count;
        const double Delta  = Value - Mean;
        Mean               += Delta / static_cast<double>(Count);
        const double Delta2 = Value - Mean;
        M2                 += Delta * Delta2;
    }

    /**
     * @brief 返回样本方差（n−1）。
     * @return 方差；样本数不足 2 时为 0。
     */
    [[nodiscard]] double sampleVariance() const {
        return Count > 1 ? M2 / static_cast<double>(Count - 1) : 0.0;
    }

    /**
     * @brief 返回样本标准差（n−1）。
     * @return 标准差；样本数不足 2 时为 0。
     */
    [[nodiscard]] double stddev() const {
        return std::sqrt(sampleVariance());
    }
};

/**
 * @brief 返回已排序样本在给定分位点的值（线性插值）。
 * @param Sorted 已排序样本。
 * @param Quantile 分位点（0.0–1.0）。
 * @return 分位值。
 */
inline double percentileOfSorted(const std::vector<double> &Sorted, double Quantile) {
    if (Sorted.empty()) {
        return 0.0;
    }
    if (Sorted.size() == 1) {
        return Sorted.front();
    }

    const double Position    = Quantile * static_cast<double>(Sorted.size() - 1);
    const std::size_t Lower  = static_cast<std::size_t>(Position);
    const std::size_t Upper  = (std::min)(Lower + 1, Sorted.size() - 1);
    const double Fraction    = Position - static_cast<double>(Lower);
    return Sorted[Lower] * (1.0 - Fraction) + Sorted[Upper] * Fraction;
}

/**
 * @brief 解析时长单位名称。
 * @param Name 名称（ns/us/ms/s/min/hour/h）。
 * @return 对应的单位；未知名称返回 nullopt。
 */
inline std::optional<ETimeUnit> parseTimeUnit(std::string_view Name) {
    if (Name == "ns") {
        return ETimeUnit::Nanosecond;
    }
    if (Name == "us") {
        return ETimeUnit::Microsecond;
    }
    if (Name == "ms") {
        return ETimeUnit::Millisecond;
    }
    if (Name == "s") {
        return ETimeUnit::Second;
    }
    if (Name == "min") {
        return ETimeUnit::Minute;
    }
    if (Name == "hour" || Name == "h") {
        return ETimeUnit::Hour;
    }
    return std::nullopt;
}

/**
 * @brief 严格解析整数（必须整串消费）。
 * @param Text 输入文本。
 * @return 解析结果；失败返回 nullopt。
 */
inline std::optional<std::int64_t> parseInteger(std::string_view Text) {
    std::int64_t Value = 0;
    const auto [Ptr, Ec] = std::from_chars(Text.data(), Text.data() + Text.size(), Value);
    if (Ec != std::errc() || Ptr != Text.data() + Text.size()) {
        return std::nullopt;
    }
    return Value;
}

/**
 * @brief 人类可读的速率格式化（1.23 M/s、45.6 G/s）。
 * @param OpsPerSecond 每秒操作数。
 * @return 格式化字符串。
 */
inline std::string formatThroughput(double OpsPerSecond) {
    if (!std::isfinite(OpsPerSecond) || OpsPerSecond <= 0.0) {
        return "0/s";
    }
    if (OpsPerSecond >= 1e9) {
        return formatDouble(OpsPerSecond / 1e9) + " G/s";
    }
    if (OpsPerSecond >= 1e6) {
        return formatDouble(OpsPerSecond / 1e6) + " M/s";
    }
    if (OpsPerSecond >= 1e3) {
        return formatDouble(OpsPerSecond / 1e3) + " K/s";
    }
    return formatDouble(OpsPerSecond) + "/s";
}

/**
 * @brief 单个基准注册条目。
 * @notice 使用 C++23 std::move_only_function：move-only lambda 也可以注册；
 *         Function 为 mutable —— move_only_function::operator() 非 const，
 *         而条目经 const& 传入 runOne。
 */
struct BenchmarkEntry {
    std::string Name;
    mutable std::move_only_function<void()> Function;
};

/**
 * @brief 返回基准注册表。
 * @return 注册表引用。
 * @notice 函数内 static，首次使用时安全初始化，与各翻译单元的静态初始化顺序无关。
 */
inline std::vector<BenchmarkEntry> &getRegistry() {
    static std::vector<BenchmarkEntry> Registry;
    return Registry;
}

/**
 * @brief 注册基准（内部实现）。
 * @param Name 基准名。
 * @param Function 待测量的 void() 函数。
 * @notice 同名注册会被忽略：这是为了支持"基准头被多个翻译单元包含"的场景。
 *         两个不同基准撞名时同样会被静默忽略 —— 用 containsBenchmark() 自查。
 */
inline void registerBenchmarkImpl(std::string Name, std::move_only_function<void()> Function) {
    std::vector<BenchmarkEntry> &Registry = getRegistry();

    for (const BenchmarkEntry &Entry: Registry) {
        if (Entry.Name == Name) {
            return;
        }
    }

    Registry.push_back(BenchmarkEntry{std::move(Name), std::move(Function)});
}

/**
 * @brief 由 BENCHMARK / BENCHMARK_NAME / BENCHMARK_CAPTURE / BENCHMARK_F 宏在
 *        静态初始化时构造，完成注册。
 */
struct BenchmarkRegistrar {
    template<typename F>
    BenchmarkRegistrar(std::string Name, F &&Function) {
        registerBenchmarkImpl(std::move(Name),
                              std::move_only_function<void()>(std::forward<F>(Function)));
    }
};
} // namespace Detail

/** @brief 迭代基准模式 */

/**
 * @brief 迭代基准的配置项。
 */
struct BenchmarkOptions {
    // @brief 迭代次数；0 表示自动校准，使总耗时接近 TargetTotalNanoseconds。
    std::int64_t Iterations = 0;

    // @brief 自动校准时使用的下界。
    std::int64_t MinIterations = 1;
    // @brief 自动校准时使用的上界。
    std::int64_t MaxIterations = 1000000000LL;

    // @brief 测量前执行的预热次数。
    std::int64_t WarmupIterations = 1;

    // @brief 自动校准的目标总耗时(纳秒)。
    std::int64_t TargetTotalNanoseconds = 10000000LL; // @notice 10 ms

    // @brief 为 true 时逐次计时，输出 min/max/median/stddev/p90/p95/p99
    //        (会引入单次计时开销)。
    bool ShouldMeasureIndividualTimes = false;

    // @brief 为 true 时从均值中扣除空循环(编译器屏障)开销，使单操作耗时更贴近
    //        纯函数成本；默认 false 以保持与历史数据可比。
    bool ShouldSubtractLoopOverhead = false;

    // @brief 重复轮数：整轮测量重复 Repetitions 次，聚合出轮间 stddev。
    //        1 表示单轮（行为与旧版一致）。
    std::int64_t Repetitions = 1;

    // @brief 序列化到 JSON 时使用的时长单位。
    ETimeUnit TimeUnit = ETimeUnit::Millisecond;
};

/**
 * @brief 单个基准的测量结果。
 */
struct BenchmarkResult {
    std::string Name;
    std::int64_t Iterations           = 0;
    std::int64_t TotalTimeNanoseconds = 0; // @brief 每轮平均总耗时。
    double MeanTimeNanoseconds        = 0.0;
    double ThroughputOpsPerSecond     = 0.0;

    // @brief 实际完成的重复轮数。
    std::int64_t Repetitions = 1;
    // @brief 各轮"每轮总耗时"之间的标准差(纳秒)；Repetitions > 1 时有效。
    double RepetitionStddevTimeNanoseconds = 0.0;

    // @brief 仅在 ShouldMeasureIndividualTimes 开启时被填充（跨重复轮汇总）。
    bool HasDistribution         = false;
    double MinTimeNanoseconds    = 0.0;
    double MaxTimeNanoseconds    = 0.0;
    double MedianTimeNanoseconds = 0.0;
    double StddevTimeNanoseconds = 0.0; // @brief 样本标准差(n−1)。

    // @brief 百分位数（仅在 ShouldMeasureIndividualTimes 开启时被填充）。
    bool HasPercentiles             = false;
    double Percentile90TimeNanoseconds = 0.0;
    double Percentile95TimeNanoseconds = 0.0;
    double Percentile99TimeNanoseconds = 0.0;
};

namespace Detail{

/**
 * @brief 钳制并校验配置项。
 * @param Options 原始配置。
 * @return 校验后的配置。
 * @notice 负值/矛盾值按文档默认语义钳制，避免静默产出 1 次迭代的难查行为。
 */
inline BenchmarkOptions sanitizeOptions(const BenchmarkOptions &Options) {
    BenchmarkOptions Sanitized = Options;

    if (Sanitized.MinIterations < 1) {
        Sanitized.MinIterations = 1;
    }
    if (Sanitized.MaxIterations < Sanitized.MinIterations) {
        Sanitized.MaxIterations = Sanitized.MinIterations;
    }
    if (Sanitized.TargetTotalNanoseconds < 1) {
        Sanitized.TargetTotalNanoseconds = 10000000LL;
    }
    if (Sanitized.WarmupIterations < 0) {
        Sanitized.WarmupIterations = 0;
    }
    if (Sanitized.Repetitions < 1) {
        Sanitized.Repetitions = 1;
    }
    if (Sanitized.Iterations < 0) {
        Sanitized.Iterations = 0;
    }
    return Sanitized;
}

/**
 * @brief 多轮增长自动校准迭代次数。
 * @param Entry 基准条目。
 * @param Options 已校验的配置。
 * @return 校准出的迭代次数。
 * @notice 每轮迭代数 ×10，直到累计耗时 ≥ 目标的 1/4 或触达上界，
 *         避免单次采样被冷分支 / 调度毛刺带偏。
 */
inline std::int64_t calibrateIterations(BenchmarkEntry &Entry, const BenchmarkOptions &Options) {
    std::int64_t Count = Options.MinIterations;

    for (int Round = 0; Round < 10; ++Round) {
        const Clock::time_point Start = getTimePoint();
        for (std::int64_t I = 0; I < Count; ++I) {
            Entry.Function();
            clobberMemory();
        }
        const std::int64_t Elapsed = getNanosecondsBetween(Start, getTimePoint());

        if (Elapsed >= Options.TargetTotalNanoseconds / 4 || Count >= Options.MaxIterations) {
            break;
        }
        Count = Count > Options.MaxIterations / 10 ? Options.MaxIterations : Count * 10;
    }

    return (std::min)((std::max)(Count, Options.MinIterations), Options.MaxIterations);
}

/**
 * @brief 测量空循环（仅编译器屏障）的单迭代开销。
 * @param Iterations 迭代次数。
 * @return 单迭代开销（纳秒）。
 */
inline std::int64_t measureLoopOverheadNs(std::int64_t Iterations) {
    const std::int64_t Rounds = (std::min)(Iterations, std::int64_t{1000000});
    const Clock::time_point Start = getTimePoint();
    for (std::int64_t I = 0; I < Rounds; ++I) {
        clobberMemory();
    }
    const std::int64_t Elapsed = getNanosecondsBetween(Start, getTimePoint());
    return Elapsed / (std::max)(Rounds, std::int64_t{1});
}
} // namespace Detail

/**
 * @brief 以唯一名称注册基准。
 * @param Name 基准名。
 * @param Function 待测量的 void() 可调用对象（函数指针 / std::function / lambda）。
 * @notice 同名注册会被忽略，因此被多个翻译单元包含的基准头只会注册一次；
 *         用 containsBenchmark() 检查是否已存在同名基准。
 */
template<typename F>
    requires std::is_invocable_v<std::remove_cvref_t<F> &>
void registerBenchmark(std::string Name, F &&Function) {
    Detail::registerBenchmarkImpl(std::move(Name),
                                  std::move_only_function<void()>(std::forward<F>(Function)));
}

/**
 * @brief 检查是否已注册指定名称的基准。
 * @param Name 基准名。
 * @return 是否已注册。
 */
inline bool containsBenchmark(std::string_view Name) {
    for (const Detail::BenchmarkEntry &Entry: Detail::getRegistry()) {
        if (Entry.Name == Name) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 返回已注册的基准数量。
 * @return 注册数。
 */
inline std::size_t registeredBenchmarkCount() {
    return Detail::getRegistry().size();
}

/**
 * @brief 返回全部已注册基准名（按注册顺序）。
 * @return 名字列表。
 */
inline std::vector<std::string> registeredBenchmarkNames() {
    std::vector<std::string> Names;
    Names.reserve(Detail::getRegistry().size());
    for (const Detail::BenchmarkEntry &Entry: Detail::getRegistry()) {
        Names.push_back(Entry.Name);
    }
    return Names;
}

/**
 * @brief 运行单个已注册的基准。
 * @param Entry 基准条目。
 * @param Options 配置项（内部会校验钳制）。
 * @return 该基准的测量结果。
 */
inline BenchmarkResult runOne(Detail::BenchmarkEntry &Entry, const BenchmarkOptions &RawOptions) {
    const BenchmarkOptions Options = Detail::sanitizeOptions(RawOptions);

    BenchmarkResult Result;
    Result.Name        = Entry.Name;
    Result.Repetitions = Options.Repetitions;

    // @brief 预热(通常用于预热缓存 / 分支预测)。
    for (std::int64_t Index = 0; Index < Options.WarmupIterations; ++Index) {
        Entry.Function();
    }

    // @brief 确定迭代次数，需要时进行多轮增长校准。
    std::int64_t Iterations = Options.Iterations;
    if (Iterations <= 0) {
        Iterations = Detail::calibrateIterations(Entry, Options);
    }
    Iterations = (std::max)(Iterations, std::int64_t{1});
    Result.Iterations = Iterations;

    // @brief 个体计时样本的存储策略：跨所有重复轮的样本总量上限 4M(约 32 MB)，
    //        超限时等距抽样，避免自动校准出大量迭代时内存失控。
    constexpr std::int64_t kMaxStoredSamples = 1LL << 22;
    std::int64_t SampleStride = 1;
    std::vector<double> AllSamples;
    Detail::OnlineStats SampleStats;
    if (Options.ShouldMeasureIndividualTimes) {
        const std::int64_t TotalCalls = Iterations * Options.Repetitions;
        SampleStride = (std::max)(std::int64_t{1},
                                  (TotalCalls + kMaxStoredSamples - 1) / kMaxStoredSamples);
        AllSamples.reserve(static_cast<std::size_t>((std::min)(TotalCalls, kMaxStoredSamples)));
    }

    std::vector<std::int64_t> RepetitionTotals;
    std::vector<double> RepetitionMeans;
    RepetitionTotals.reserve(static_cast<std::size_t>(Options.Repetitions));
    RepetitionMeans.reserve(static_cast<std::size_t>(Options.Repetitions));

    std::int64_t CallIndex = 0;
    for (std::int64_t Repetition = 0; Repetition < Options.Repetitions; ++Repetition) {
        const Clock::time_point Start = Detail::getTimePoint();
        for (std::int64_t Index = 0; Index < Iterations; ++Index) {
            if (Options.ShouldMeasureIndividualTimes) {
                const Clock::time_point IterationStart = Detail::getTimePoint();
                Entry.Function();
                const Clock::time_point IterationEnd = Detail::getTimePoint();
                const double Time = static_cast<double>(
                    Detail::getNanosecondsBetween(IterationStart, IterationEnd));

                if ((CallIndex % SampleStride) == 0) {
                    AllSamples.push_back(Time);
                    SampleStats.add(Time);
                }
                ++CallIndex;
            }
            else {
                Entry.Function();
                clobberMemory();
            }
        }
        const std::int64_t Total = Detail::getNanosecondsBetween(Start, Detail::getTimePoint());
        RepetitionTotals.push_back(Total);
        RepetitionMeans.push_back(static_cast<double>(Total) / static_cast<double>(Iterations));
    }

    // @brief 汇总：总耗时取各轮平均，均值 = 平均总耗时 / 迭代次数。
    std::int64_t TotalSum = 0;
    for (std::int64_t Total: RepetitionTotals) {
        TotalSum += Total;
    }
    const std::int64_t TotalTime = TotalSum / Options.Repetitions;
    Result.TotalTimeNanoseconds = TotalTime;

    const double OverheadPerIteration =
        Options.ShouldSubtractLoopOverhead
            ? static_cast<double>(Detail::measureLoopOverheadNs(Iterations))
            : 0.0;
    Result.MeanTimeNanoseconds =
        (std::max)(0.0, static_cast<double>(TotalTime) / static_cast<double>(Iterations) -
                            OverheadPerIteration);

    const double TotalSeconds = static_cast<double>(TotalTime) / 1e9;
    Result.ThroughputOpsPerSecond =
        TotalSeconds > 0.0 ? static_cast<double>(Iterations) / TotalSeconds : 0.0;

    // @brief 重复轮之间的抖动（轮级均值标准差）。
    if (Options.Repetitions > 1) {
        Detail::OnlineStats RepetitionStats;
        for (double Mean: RepetitionMeans) {
            RepetitionStats.add(Mean);
        }
        Result.RepetitionStddevTimeNanoseconds = RepetitionStats.stddev();
    }

    // @brief 分布统计：跨重复轮汇总的个体样本（样本标准差 n−1）。
    if (Options.ShouldMeasureIndividualTimes && !AllSamples.empty()) {
        std::sort(AllSamples.begin(), AllSamples.end());

        Result.HasDistribution    = true;
        Result.MinTimeNanoseconds = AllSamples.front();
        Result.MaxTimeNanoseconds = AllSamples.back();
        Result.MedianTimeNanoseconds = Detail::percentileOfSorted(AllSamples, 0.50);
        Result.StddevTimeNanoseconds = SampleStats.stddev();

        Result.HasPercentiles             = true;
        Result.Percentile90TimeNanoseconds = Detail::percentileOfSorted(AllSamples, 0.90);
        Result.Percentile95TimeNanoseconds = Detail::percentileOfSorted(AllSamples, 0.95);
        Result.Percentile99TimeNanoseconds = Detail::percentileOfSorted(AllSamples, 0.99);
    }

    return Result;
}

/**
 * @brief 按名字运行单个已注册的基准。
 * @param Name 基准名。
 * @param Options 配置项。
 * @return 该基准的测量结果。
 * @throw std::runtime_error 未找到指定名称。
 */
inline BenchmarkResult runOne(const std::string &Name,
                              const BenchmarkOptions &Options = BenchmarkOptions()) {
    Detail::BenchmarkEntry *Found = nullptr;
    for (Detail::BenchmarkEntry &Entry: Detail::getRegistry()) {
        if (Entry.Name == Name) {
            Found = &Entry;
            break;
        }
    }

    if (Found == nullptr) {
        throwBenchmarkError("benchmark not found: " + Name);
    }

    return runOne(*Found, Options);
}

/**
 * @brief 运行所有已注册的基准。
 * @param Options 配置项。
 * @param Filter 名字过滤（'*'/'?' 通配符；空串运行全部）。
 * @return 按注册顺序排列的测量结果。
 */
inline std::vector<BenchmarkResult> runAll(const BenchmarkOptions &Options, std::string_view Filter) {
    std::vector<BenchmarkResult> Results;
    for (Detail::BenchmarkEntry &Entry: Detail::getRegistry()) {
        if (!Filter.empty() && !Detail::wildcardMatch(Filter, Entry.Name)) {
            continue;
        }
        Results.push_back(runOne(Entry, Options));
    }
    return Results;
}

/**
 * @brief 运行所有已注册的基准。
 * @param Options 配置项。
 * @return 按注册顺序排列的测量结果。
 */
inline std::vector<BenchmarkResult> runAll(const BenchmarkOptions &Options = BenchmarkOptions()) {
    return runAll(Options, {});
}

/**
 * @brief 将迭代基准结果序列化为 JSON 字符串。
 * @param Results 测量结果列表。
 * @param Options 配置项。
 * @return JSON 字符串。
 */
inline std::string serializeJson(const std::vector<BenchmarkResult> &Results,
                                 const BenchmarkOptions &Options) {
    Detail::JsonWriter Writer(true, 2);
    Writer.beginObject();

    Writer.writeKey("time_unit");
    Writer.writeString(Detail::getTimeUnitName(Options.TimeUnit));

    Writer.writeKey("benchmarks");
    Writer.beginArray();

    for (const BenchmarkResult &Result: Results) {
        Writer.beginObject();

        Writer.writeKey("name");
        Writer.writeString(Result.Name);

        Writer.writeKey("iterations");
        Writer.writeInt(Result.Iterations);

        Writer.writeKey("repetitions");
        Writer.writeInt(Result.Repetitions);

        Writer.writeKey("total_time");
        Writer.writeDouble(Detail::convertNanoseconds(Result.TotalTimeNanoseconds, Options.TimeUnit));

        Writer.writeKey("mean_time");
        Writer.writeDouble(Detail::convertNanoseconds(Result.MeanTimeNanoseconds, Options.TimeUnit));

        if (Result.Repetitions > 1) {
            Writer.writeKey("repetition_stddev_time");
            Writer.writeDouble(Detail::convertNanoseconds(Result.RepetitionStddevTimeNanoseconds,
                                                          Options.TimeUnit));
        }

        if (Result.HasDistribution) {
            Writer.writeKey("min_time");
            Writer.writeDouble(Detail::convertNanoseconds(Result.MinTimeNanoseconds, Options.TimeUnit));

            Writer.writeKey("max_time");
            Writer.writeDouble(Detail::convertNanoseconds(Result.MaxTimeNanoseconds, Options.TimeUnit));

            Writer.writeKey("median_time");
            Writer.writeDouble(Detail::convertNanoseconds(Result.MedianTimeNanoseconds, Options.TimeUnit));

            Writer.writeKey("stddev_time");
            Writer.writeDouble(Detail::convertNanoseconds(Result.StddevTimeNanoseconds, Options.TimeUnit));

            if (Result.HasPercentiles) {
                Writer.writeKey("p90_time");
                Writer.writeDouble(Detail::convertNanoseconds(Result.Percentile90TimeNanoseconds,
                                                              Options.TimeUnit));

                Writer.writeKey("p95_time");
                Writer.writeDouble(Detail::convertNanoseconds(Result.Percentile95TimeNanoseconds,
                                                              Options.TimeUnit));

                Writer.writeKey("p99_time");
                Writer.writeDouble(Detail::convertNanoseconds(Result.Percentile99TimeNanoseconds,
                                                              Options.TimeUnit));
            }
        }

        Writer.writeKey("throughput_ops_per_second");
        Writer.writeDouble(Result.ThroughputOpsPerSecond);

        Writer.endObject();
    }

    Writer.endArray();
    Writer.endObject();
    return Writer.toString();
}

/**
 * @brief 将迭代基准结果以 JSON 写入文件。
 * @param Path 输出路径。
 * @param Results 测量结果列表。
 * @param Options 配置项。
 * @notice 会覆盖已有文件。
 * @throw std::runtime_error 打开或写入失败。
 */
inline void writeJson(const std::string &Path,
                      const std::vector<BenchmarkResult> &Results,
                      const BenchmarkOptions &Options = BenchmarkOptions()) {
    std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
    if (!Output) {
        throwBenchmarkError("cannot open output file: " + Path);
    }

    const std::string Text = serializeJson(Results, Options);
    Output.write(Text.data(), static_cast<std::streamsize>(Text.size()));
    Output.flush();
    if (!Output) {
        throwBenchmarkError("failed to write output file: " + Path);
    }
}

/**
 * @brief 运行所有基准并将 JSON 写入文件。
 * @param JsonPath 输出路径。
 * @param Options 配置项。
 * @param Filter 名字过滤（'*'/'?' 通配符；空串运行全部）。
 * @return 成功返回 0，失败返回 1。
 */
inline int runAll(const std::string &JsonPath,
                  const BenchmarkOptions &Options,
                  std::string_view Filter) {
    BM_TRY {
        writeJson(JsonPath, runAll(Options, Filter), Options);
        return 0;
    }
    BM_CATCH (Exception) {
        std::cerr << "benchmark error: " << Exception.what() << "\n";
        return 1;
    }
}

/**
 * @brief 运行所有基准并将 JSON 写入文件。
 * @param JsonPath 输出路径。
 * @param Options 配置项。
 * @return 成功返回 0，失败返回 1。
 */
inline int runAll(const std::string &JsonPath,
                  const BenchmarkOptions &Options = BenchmarkOptions()) {
    return runAll(JsonPath, Options, {});
}

/** @brief 按帧分析模式 */

/**
 * @brief 单个命名代码段的聚合统计。
 */
struct SectionStats {
    std::string Name;

    // @brief 跨所有记录的调用统计。
    std::int64_t CallCount            = 0;
    std::int64_t TotalTimeNanoseconds = 0;
    std::int64_t MinTimeNanoseconds   = 0;
    std::int64_t MaxTimeNanoseconds   = 0;
    double MeanTimeNanoseconds        = 0.0;
    double StddevTimeNanoseconds      = 0.0; // @brief 样本标准差(n−1)。

    // @brief 跨该段出现过的帧的统计。
    std::int64_t AppearedFrameCount      = 0;
    std::int64_t FrameCallCountMin       = 0;
    std::int64_t FrameCallCountMax       = 0;
    double FrameCallCountMean            = 0.0;
    std::int64_t FrameTimeNanosecondsMin = 0;
    std::int64_t FrameTimeNanosecondsMax = 0;
    double FrameTimeNanosecondsMean      = 0.0;
};

/**
 * @brief 单次测量完成后的 JSON 立即输出目标。
 */
enum class EMeasurementSink {
    None,     // @brief 不立即输出(仅累积)。
    StdOut,   // @brief 写入 stdout。
    StdErr,   // @brief 写入 stderr。
    File,     // @brief 追加写入配置的文件。
    Callback, // @brief 转发给配置的回调。
};

/**
 * @brief 计时作用域内记录的一个打桩点。
 * @notice ElapsedNanoseconds 表示相对上一个打桩点(或计时起点)的耗时；
 *         StartNanoseconds 为墙上时钟 epoch 纳秒（供 trace 对齐）。
 */
struct CheckpointRecord {
    std::string Name;
    std::int64_t StartNanoseconds   = 0;
    std::int64_t ElapsedNanoseconds = 0;
};

/**
 * @brief 一次完成的测量。
 */
struct MeasurementRecord {
    std::string Name;
    std::int64_t StartNanoseconds   = 0;       // @brief 测量开始的墙上时钟 epoch 纳秒。
    std::int64_t ElapsedNanoseconds = 0;       // @brief 本次总耗时。
    std::int64_t Sequence           = 0;       // @brief 所有测量中的全局序号。
    std::int64_t FrameIndex         = 0;       // @brief 1 起算的当前帧；未开帧为 0。
    std::int64_t FrameCallIndex     = 0;       // @brief 帧内第几次调用(1 起)；未开帧为 0。
    std::uint64_t ThreadId          = 0;       // @brief 记录线程的稳定标识（trace 的 tid）。
    std::vector<CheckpointRecord> Checkpoints; // @brief 计时作用域内记录的打桩点。
};

namespace Detail{
/**
 * @brief manager 内部的按段累加器。
 */
struct SectionAccumulator {
    std::string Name;

    std::int64_t CallCount            = 0;
    std::int64_t TotalTimeNanoseconds = 0;
    std::int64_t MinTimeNanoseconds   = std::numeric_limits<std::int64_t>::max();
    std::int64_t MaxTimeNanoseconds   = 0;
    OnlineStats TimeStats; // @brief Welford 累计：均值与样本方差。

    // @brief 当前(未结束)帧的计数。
    std::int64_t FrameCallCount       = 0;
    std::int64_t FrameTimeNanoseconds = 0;

    // @brief 跨该段出现过的帧的聚合。
    std::int64_t AppearedFrameCount = 0;
    std::int64_t FrameCallCountSum  = 0;
    std::int64_t FrameCallCountMin  = std::numeric_limits<std::int64_t>::max();
    std::int64_t FrameCallCountMax  = 0;
    std::int64_t FrameTimeSum       = 0;
    std::int64_t FrameTimeMin       = std::numeric_limits<std::int64_t>::max();
    std::int64_t FrameTimeMax       = 0;
};

/**
 * @brief 单线程 manager 使用的空锁策略。
 * @notice 空实现会被优化器完全消除，因此单线程版本零同步开销。
 */
struct NoOpLock {
    void lock() {
    }

    void unlock() {
    }
};

/**
 * @brief 将单次测量序列化为单行 JSON 对象。
 * @param Record 测量记录。
 * @param Unit 时间单位。
 * @return JSON 字符串。
 */
inline std::string serializeMeasurement(const MeasurementRecord &Record, ETimeUnit Unit) {
    JsonWriter Writer(false);

    Writer.beginObject();
    Writer.writeKey("name");
    Writer.writeString(Record.Name);
    Writer.writeKey("elapsed");
    Writer.writeDouble(convertNanoseconds(Record.ElapsedNanoseconds, Unit));
    Writer.writeKey("unit");
    Writer.writeString(getTimeUnitName(Unit));
    Writer.writeKey("start_ns");
    Writer.writeInt(Record.StartNanoseconds);
    Writer.writeKey("sequence");
    Writer.writeInt(Record.Sequence);
    Writer.writeKey("frame_index");
    Writer.writeInt(Record.FrameIndex);
    Writer.writeKey("frame_call_index");
    Writer.writeInt(Record.FrameCallIndex);
    Writer.writeKey("thread_id");
    // @notice 取低 63 位，保证 JSON 中始终为可读的正数。
    Writer.writeInt(static_cast<std::int64_t>(Record.ThreadId & 0x7FFFFFFFFFFFFFFFULL));

    if (!Record.Checkpoints.empty()) {
        Writer.writeKey("checkpoints");
        Writer.beginArray();
        for (const CheckpointRecord &Checkpoint: Record.Checkpoints) {
            Writer.beginObject();
            Writer.writeKey("name");
            Writer.writeString(Checkpoint.Name);
            Writer.writeKey("start_ns");
            Writer.writeInt(Checkpoint.StartNanoseconds);
            Writer.writeKey("elapsed");
            Writer.writeDouble(convertNanoseconds(Checkpoint.ElapsedNanoseconds, Unit));
            Writer.endObject();
        }
        Writer.endArray();
    }

    Writer.endObject();
    return Writer.toString();
}
} // namespace Detail

template<typename ManagerT>
class BenchmarkTimerBase;

namespace Detail{
/**
 * @brief 两个 manager 共享的实现。
 * @param LockT 同步策略：单线程用 NoOpLock，线程安全用 std::mutex。
 * @notice 两者是独立的类型、独立的单例。
 * @notice 热路径设计：recordTime 只做 Welford 累计与轻量 record 构建，
 *         JSON 序列化仅在 sink 使能或显式导出时发生，且全部在锁外执行。
 */
template<typename LockT>
class BenchmarkManagerBase {
public:
    using TimerType = BenchmarkTimerBase<BenchmarkManagerBase<LockT> >;

    /**
     * @brief 返回单例。
     * @return 单例引用。
     */
    static BenchmarkManagerBase &get() {
        static BenchmarkManagerBase Instance;
        return Instance;
    }

    /**
     * @brief 记录命名段的一次调用，耗时 Nanoseconds。
     * @param Name 段名。
     * @param Nanoseconds 本次耗时。
     * @notice 同时把完成的测量发往配置的 sink(见 setMeasurementSink)。
     */
    void recordTime(const std::string &Name, std::int64_t Nanoseconds) {
        recordTime(Name, Nanoseconds, 0, std::vector<CheckpointRecord>());
    }

    /**
     * @brief 记录命名段的一次调用，并附带起始时间与打桩点。
     * @param Name 段名。
     * @param Nanoseconds 本次耗时。
     * @param StartNanoseconds 测量开始的墙上时钟 epoch 纳秒时间。
     * @param Checkpoints 打桩点列表。
     * @notice 每个打桩点的耗时相对上一个打桩点(或计时起点)。
     */
    void recordTime(const std::string &Name,
                    std::int64_t Nanoseconds,
                    std::int64_t StartNanoseconds,
                    std::vector<CheckpointRecord> Checkpoints) {
        if (Nanoseconds < 0) {
            Nanoseconds = 0;
        }

        std::optional<MeasurementRecord> ToEmit;
        EMeasurementSink SinkKind = EMeasurementSink::None;
        std::string FilePath;
        std::function<void(const std::string &)> Callback;
        ETimeUnit Unit = ETimeUnit::Millisecond;

        {
            std::lock_guard<LockT> Guard(Lock);

            Detail::SectionAccumulator &Section = findOrCreate(Name);
            ++Section.CallCount;
            Section.TotalTimeNanoseconds += Nanoseconds;
            Section.MinTimeNanoseconds   = (std::min)(Section.MinTimeNanoseconds, Nanoseconds);
            Section.MaxTimeNanoseconds   = (std::max)(Section.MaxTimeNanoseconds, Nanoseconds);
            Section.TimeStats.add(static_cast<double>(Nanoseconds));

            ++Section.FrameCallCount;
            Section.FrameTimeNanoseconds += Nanoseconds;

            const bool ShouldStore = ShouldStoreMeasurements;
            const bool ShouldEmit  = MeasurementSink != EMeasurementSink::None;
            if (ShouldStore || ShouldEmit) {
                MeasurementRecord Record;
                Record.Name               = Name;
                Record.StartNanoseconds   = StartNanoseconds;
                Record.ElapsedNanoseconds = Nanoseconds;
                Record.Sequence           = ++MeasurementSequence;
                Record.FrameIndex         = HasOpenFrame ? TotalFrameCount + 1 : 0;
                Record.FrameCallIndex     = Section.FrameCallCount;
                Record.ThreadId           = currentThreadId();
                Record.Checkpoints        = std::move(Checkpoints);

                if (ShouldStore) {
                    MeasurementRecords.push_back(Record);
                }
                if (ShouldEmit) {
                    ToEmit = std::move(Record);
                }
            }

            SinkKind = MeasurementSink;
            if (SinkKind == EMeasurementSink::File) {
                FilePath = MeasurementFilePath;
            }
            else if (SinkKind == EMeasurementSink::Callback) {
                Callback = MeasurementCallback;
            }
            Unit = TimeUnit;
        }

        // @brief 序列化与输出全部在锁外完成：回调可安全地重入 manager。
        if (ToEmit.has_value()) {
            emitMeasurement(SinkKind, FilePath, Callback, serializeMeasurement(*ToEmit, Unit));
        }
    }

    /**
     * @brief 标记新一帧的开始。
     * @notice 若已有未结束的帧，会先将其结算。
     */
    void beginFrame() {
        std::lock_guard<LockT> Guard(Lock);

        if (HasOpenFrame) {
            finalizeCurrentFrame();
        }
        else {
            // @brief 丢弃任何帧开始前记录的游离计数。
            for (Detail::SectionAccumulator &Section: Sections) {
                Section.FrameCallCount       = 0;
                Section.FrameTimeNanoseconds = 0;
            }
        }

        HasOpenFrame = true;
    }

    /**
     * @brief 标记当前帧结束，并把计数并入按帧统计。
     */
    void endFrame() {
        std::lock_guard<LockT> Guard(Lock);

        if (!HasOpenFrame) {
            return;
        }

        finalizeCurrentFrame();
        HasOpenFrame = false;
    }

    /**
     * @brief 返回一个在作用域结束时记录的 RAII 计时器。
     * @param Name 段名。
     * @return RAII 计时器。
     * @notice [[nodiscard]]：丢弃返回的计时器（立即析构、记为 0）通常是误用。
     */
    [[nodiscard]] TimerType measure(const std::string &Name);

    /**
     * @brief 返回按首次出现顺序排列的聚合统计。
     * @return SectionStats 列表。
     */
    std::vector<SectionStats> getStats() const {
        std::lock_guard<LockT> Guard(Lock);
        return buildStats();
    }

    /**
     * @brief 返回已统计的总帧数。
     * @return 总帧数。
     */
    std::int64_t getTotalFrameCount() const {
        std::lock_guard<LockT> Guard(Lock);
        return TotalFrameCount;
    }

    /**
     * @brief 清空所有累计数据(统计与测量记录)。
     */
    void reset() {
        std::lock_guard<LockT> Guard(Lock);
        Sections.clear();
        SectionIndex.clear();
        TotalFrameCount = 0;
        HasOpenFrame    = false;
        MeasurementRecords.clear();
        MeasurementSequence = 0;
    }

    /**
     * @brief 设置序列化到 JSON 时使用的时长单位。
     * @param Unit 时间单位。
     */
    void setTimeUnit(ETimeUnit Unit) {
        std::lock_guard<LockT> Guard(Lock);
        TimeUnit = Unit;
    }

    /**
     * @brief 返回当前时长单位。
     * @return 时间单位。
     */
    ETimeUnit getTimeUnit() const {
        std::lock_guard<LockT> Guard(Lock);
        return TimeUnit;
    }

    /**
     * @brief 设置单次测量 JSON 的立即输出目标。
     * @param SinkKind 输出目标。
     */
    void setMeasurementSink(EMeasurementSink SinkKind) {
        std::lock_guard<LockT> Guard(Lock);
        MeasurementSink = SinkKind;
    }

    /**
     * @brief 设置 EMeasurementSink::File 使用的文件。
     * @param Path 文件路径。
     * @notice 每次测量追加一行；文件句柄保持常开（避免每条测量重新 open）。
     *         关闭句柄同时持 SinkLock，避免与正在进行的写入竞争。
     */
    void setMeasurementFile(const std::string &Path) {
        std::lock_guard<LockT> Guard(Lock);
        std::lock_guard<LockT> SinkGuard(SinkLock);
        if (MeasurementOutput.is_open()) {
            MeasurementOutput.close();
        }
        MeasurementFilePath = Path;
    }

    /**
     * @brief 设置 EMeasurementSink::Callback 使用的回调。
     * @param Callback 回调函数。
     */
    void setMeasurementCallback(std::function<void(const std::string &)> Callback) {
        std::lock_guard<LockT> Guard(Lock);
        MeasurementCallback = std::move(Callback);
    }

    /**
     * @brief 控制是否在内存中累积完成的测量。
     * @param ShouldStore 是否累积。
     */
    void setShouldStoreMeasurements(bool ShouldStore) {
        std::lock_guard<LockT> Guard(Lock);
        ShouldStoreMeasurements = ShouldStore;
    }

    /**
     * @brief 返回已累积的测量记录副本。
     * @return MeasurementRecord 列表。
     */
    std::vector<MeasurementRecord> getMeasurementRecords() const {
        std::lock_guard<LockT> Guard(Lock);
        return MeasurementRecords;
    }

    /**
     * @brief 返回已累积的单次测量 JSON 列表(按需序列化)。
     * @return JSON 字符串列表。
     */
    std::vector<std::string> getMeasurementLog() const {
        std::lock_guard<LockT> Guard(Lock);
        std::vector<std::string> Result;
        Result.reserve(MeasurementRecords.size());
        for (const MeasurementRecord &Record: MeasurementRecords) {
            Result.push_back(serializeMeasurement(Record, TimeUnit));
        }
        return Result;
    }

    /**
     * @brief 清空已累积的测量记录(保留 sink 配置)。
     */
    void clearMeasurementLog() {
        std::lock_guard<LockT> Guard(Lock);
        MeasurementRecords.clear();
    }

    /**
     * @brief 把累积的单次测量写入文件，每行一条(JSON Lines)。
     * @param Path 输出路径。
     * @return 成功返回 0，失败返回 1。
     */
    int writeMeasurementLog(const std::string &Path) const {
        std::vector<MeasurementRecord> Copy;
        ETimeUnit Unit = ETimeUnit::Millisecond;
        {
            std::lock_guard<LockT> Guard(Lock);
            Copy = MeasurementRecords;
            Unit = TimeUnit;
        }

        BM_TRY {
            std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
            if (!Output) {
                throwBenchmarkError("cannot open output file: " + Path);
            }
            for (const MeasurementRecord &Record: Copy) {
                Output << serializeMeasurement(Record, Unit) << '\n';
            }
            Output.flush();
            if (!Output) {
                throwBenchmarkError("failed to write output file: " + Path);
            }
            return 0;
        }
        BM_CATCH (Exception) {
            std::cerr << "benchmark error: " << Exception.what() << "\n";
            return 1;
        }
    }

    /**
     * @brief 将聚合统计序列化为 JSON 字符串。
     * @return JSON 字符串。
     */
    std::string serializeJson() const {
        std::lock_guard<LockT> Guard(Lock);

        const std::vector<SectionStats> Stats = buildStats();

        JsonWriter Writer(true, 2);
        Writer.beginObject();

        Writer.writeKey("time_unit");
        Writer.writeString(getTimeUnitName(TimeUnit));

        Writer.writeKey("frame_count");
        Writer.writeInt(TotalFrameCount);

        Writer.writeKey("sections");
        Writer.beginArray();

        for (const SectionStats &Section: Stats) {
            Writer.beginObject();

            Writer.writeKey("name");
            Writer.writeString(Section.Name);

            Writer.writeKey("call_count");
            Writer.writeInt(Section.CallCount);

            Writer.writeKey("total_time");
            Writer.writeDouble(convertNanoseconds(Section.TotalTimeNanoseconds, TimeUnit));

            Writer.writeKey("min_time");
            Writer.writeDouble(convertNanoseconds(Section.MinTimeNanoseconds, TimeUnit));

            Writer.writeKey("max_time");
            Writer.writeDouble(convertNanoseconds(Section.MaxTimeNanoseconds, TimeUnit));

            Writer.writeKey("mean_time");
            Writer.writeDouble(convertNanoseconds(Section.MeanTimeNanoseconds, TimeUnit));

            Writer.writeKey("stddev_time");
            Writer.writeDouble(convertNanoseconds(Section.StddevTimeNanoseconds, TimeUnit));

            Writer.writeKey("frame_count");
            Writer.writeInt(Section.AppearedFrameCount);

            Writer.writeKey("frame_call_count_min");
            Writer.writeInt(Section.FrameCallCountMin);

            Writer.writeKey("frame_call_count_max");
            Writer.writeInt(Section.FrameCallCountMax);

            Writer.writeKey("frame_call_count_mean");
            Writer.writeDouble(Section.FrameCallCountMean);

            Writer.writeKey("frame_time_min");
            Writer.writeDouble(convertNanoseconds(Section.FrameTimeNanosecondsMin, TimeUnit));

            Writer.writeKey("frame_time_max");
            Writer.writeDouble(convertNanoseconds(Section.FrameTimeNanosecondsMax, TimeUnit));

            Writer.writeKey("frame_time_mean");
            Writer.writeDouble(convertNanoseconds(Section.FrameTimeNanosecondsMean, TimeUnit));

            Writer.endObject();
        }

        Writer.endArray();
        Writer.endObject();
        return Writer.toString();
    }

    /**
     * @brief 将聚合统计以 JSON 写入文件。
     * @param Path 输出路径。
     * @return 成功返回 0，失败返回 1。
     * @notice 会覆盖已有文件。
     */
    int writeJson(const std::string &Path) const {
        BM_TRY {
            const std::string Text = serializeJson();

            std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
            if (!Output) {
                throwBenchmarkError("cannot open output file: " + Path);
            }
            Output.write(Text.data(), static_cast<std::streamsize>(Text.size()));
            Output.flush();
            if (!Output) {
                throwBenchmarkError("failed to write output file: " + Path);
            }
            return 0;
        }
        BM_CATCH (Exception) {
            std::cerr << "benchmark error: " << Exception.what() << "\n";
            return 1;
        }
    }

    /**
     * @brief 将累积的测量序列化为 Chrome Trace 事件格式。
     * @return trace JSON 字符串。
     * @notice 输出可直接在 chrome://tracing 或 Perfetto 中打开；时间单位为微秒，
     *         事件按开始时间排序，tid 为真实线程标识。
     */
    std::string serializeTrace() const {
        std::vector<MeasurementRecord> Copy;
        {
            std::lock_guard<LockT> Guard(Lock);
            Copy = MeasurementRecords;
        }

        struct TraceEvent {
            std::string Name;
            double StartMicroseconds;
            double DurationMicroseconds;
            std::uint64_t ThreadId;
        };

        std::vector<TraceEvent> Events;
        Events.reserve(Copy.size() * 2);
        for (const MeasurementRecord &Record: Copy) {
            Events.push_back(TraceEvent{Record.Name,
                                        static_cast<double>(Record.StartNanoseconds) / 1000.0,
                                        static_cast<double>(Record.ElapsedNanoseconds) / 1000.0,
                                        Record.ThreadId});
            for (const CheckpointRecord &Checkpoint: Record.Checkpoints) {
                Events.push_back(TraceEvent{Checkpoint.Name,
                                            static_cast<double>(Checkpoint.StartNanoseconds) / 1000.0,
                                            static_cast<double>(Checkpoint.ElapsedNanoseconds) / 1000.0,
                                            Record.ThreadId});
            }
        }
        std::sort(Events.begin(), Events.end(),
                  [](const TraceEvent &Left, const TraceEvent &Right) {
                      return Left.StartMicroseconds < Right.StartMicroseconds;
                  });

        JsonWriter Writer(false);

        Writer.beginObject();
        Writer.writeKey("traceEvents");
        Writer.beginArray();

        for (const TraceEvent &Event: Events) {
            Writer.beginObject();
            Writer.writeKey("name");
            Writer.writeString(Event.Name);
            Writer.writeKey("cat");
            Writer.writeString("benchmark");
            Writer.writeKey("ph");
            Writer.writeString("X");
            Writer.writeKey("ts");
            Writer.writeDouble(Event.StartMicroseconds);
            Writer.writeKey("dur");
            Writer.writeDouble(Event.DurationMicroseconds);
            Writer.writeKey("pid");
            Writer.writeInt(0);
            Writer.writeKey("tid");
            Writer.writeInt(static_cast<std::int64_t>(Event.ThreadId & 0x7FFFFFFFFFFFFFFFULL));
            Writer.endObject();
        }

        Writer.endArray();
        Writer.writeKey("displayTimeUnit");
        Writer.writeString("ms");
        Writer.endObject();
        return Writer.toString();
    }

    /**
     * @brief 将 Chrome Trace 事件写入文件。
     * @param Path 输出路径。
     * @return 成功返回 0，失败返回 1。
     */
    int writeTrace(const std::string &Path) const {
        BM_TRY {
            const std::string Text = serializeTrace();

            std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
            if (!Output) {
                throwBenchmarkError("cannot open output file: " + Path);
            }
            Output.write(Text.data(), static_cast<std::streamsize>(Text.size()));
            Output.flush();
            if (!Output) {
                throwBenchmarkError("failed to write output file: " + Path);
            }
            return 0;
        }
        BM_CATCH (Exception) {
            std::cerr << "benchmark error: " << Exception.what() << "\n";
            return 1;
        }
    }

private:
    BenchmarkManagerBase() = default;

    ~BenchmarkManagerBase() = default;

    BenchmarkManagerBase(const BenchmarkManagerBase &) = delete;

    BenchmarkManagerBase &operator=(const BenchmarkManagerBase &) = delete;

    /**
     * @brief 查找或创建指定名称的累加器。
     * @param Name 段名。
     * @return 累加器引用。
     * @notice 调用方必须已持有锁；unordered_map 索引使查找 O(1)（均值），
     *         vector 保持首次出现顺序。
     */
    Detail::SectionAccumulator &findOrCreate(const std::string &Name) {
        const auto It = SectionIndex.find(Name);
        if (It != SectionIndex.end()) {
            return Sections[It->second];
        }

        const std::size_t Index = Sections.size();
        SectionIndex.emplace(Name, Index);
        Sections.emplace_back();
        Sections.back().Name = Name;
        return Sections.back();
    }

    /**
     * @brief 结算当前帧。
     * @notice 调用方必须已持有锁。
     */
    void finalizeCurrentFrame() {
        for (Detail::SectionAccumulator &Section: Sections) {
            if (Section.FrameCallCount > 0) {
                ++Section.AppearedFrameCount;
                Section.FrameCallCountSum += Section.FrameCallCount;
                Section.FrameCallCountMin = (std::min)(Section.FrameCallCountMin, Section.FrameCallCount);
                Section.FrameCallCountMax = (std::max)(Section.FrameCallCountMax, Section.FrameCallCount);
                Section.FrameTimeSum      += Section.FrameTimeNanoseconds;
                Section.FrameTimeMin      = (std::min)(Section.FrameTimeMin, Section.FrameTimeNanoseconds);
                Section.FrameTimeMax      = (std::max)(Section.FrameTimeMax, Section.FrameTimeNanoseconds);
            }

            Section.FrameCallCount       = 0;
            Section.FrameTimeNanoseconds = 0;
        }

        ++TotalFrameCount;
    }

    /**
     * @brief 由内部累加器构建统计列表。
     * @return SectionStats 列表。
     * @notice 调用方必须已持有锁；均值/标准差来自 Welford 在线累计。
     */
    std::vector<SectionStats> buildStats() const {
        std::vector<SectionStats> Stats;
        Stats.reserve(Sections.size());

        for (const Detail::SectionAccumulator &Section: Sections) {
            SectionStats Item;
            Item.Name                 = Section.Name;
            Item.CallCount            = Section.CallCount;
            Item.TotalTimeNanoseconds = Section.TotalTimeNanoseconds;
            Item.MinTimeNanoseconds   = Section.CallCount > 0 ? Section.MinTimeNanoseconds : 0;
            Item.MaxTimeNanoseconds   = Section.MaxTimeNanoseconds;
            Item.MeanTimeNanoseconds  = Section.CallCount > 0 ? Section.TimeStats.Mean : 0.0;
            Item.StddevTimeNanoseconds = Section.TimeStats.stddev();

            Item.AppearedFrameCount      = Section.AppearedFrameCount;
            Item.FrameCallCountMin       = Section.AppearedFrameCount > 0 ? Section.FrameCallCountMin : 0;
            Item.FrameCallCountMax       = Section.FrameCallCountMax;
            Item.FrameTimeNanosecondsMin = Section.AppearedFrameCount > 0 ? Section.FrameTimeMin : 0;
            Item.FrameTimeNanosecondsMax = Section.FrameTimeMax;

            if (Section.AppearedFrameCount > 0) {
                Item.FrameCallCountMean =
                    static_cast<double>(Section.FrameCallCountSum) /
                    static_cast<double>(Section.AppearedFrameCount);
                Item.FrameTimeNanosecondsMean =
                    static_cast<double>(Section.FrameTimeSum) /
                    static_cast<double>(Section.AppearedFrameCount);
            }

            Stats.push_back(std::move(Item));
        }

        return Stats;
    }

    /**
     * @brief 把单次测量 JSON 发往配置的 sink。
     * @param SinkKind 输出目标。
     * @param FilePath 文件路径。
     * @param Callback 回调。
     * @param Json JSON 字符串。
     * @notice 在未持有主锁时调用，因此回调可安全地重入 manager；
     *         文件/标准流写入由 SinkLock 保护，避免多线程交错。
     */
    void emitMeasurement(EMeasurementSink SinkKind,
                         const std::string &FilePath,
                         const std::function<void(const std::string &)> &Callback,
                         const std::string &Json) {
        switch (SinkKind) {
            case EMeasurementSink::None:
                break;
            case EMeasurementSink::StdOut: {
                std::lock_guard<LockT> SinkGuard(SinkLock);
                const std::string Line = Json + "\n";
                std::cout.write(Line.data(), static_cast<std::streamsize>(Line.size()));
                std::cout.flush();
                break;
            }
            case EMeasurementSink::StdErr: {
                std::lock_guard<LockT> SinkGuard(SinkLock);
                const std::string Line = Json + "\n";
                std::cerr.write(Line.data(), static_cast<std::streamsize>(Line.size()));
                std::cerr.flush();
                break;
            }
            case EMeasurementSink::File: {
                std::lock_guard<LockT> SinkGuard(SinkLock);
                if (!MeasurementOutput.is_open()) {
                    MeasurementOutput.open(FilePath, std::ios::app | std::ios::binary);
                }
                if (MeasurementOutput) {
                    MeasurementOutput << Json << '\n';
                    MeasurementOutput.flush();
                }
                else {
                    std::cerr << "benchmark warning: cannot write measurement file: "
                              << FilePath << "\n";
                }
                break;
            }
            case EMeasurementSink::Callback:
                if (Callback) {
                    Callback(Json);
                }
                break;
        }
    }

    mutable LockT Lock;
    std::vector<Detail::SectionAccumulator> Sections;
    std::unordered_map<std::string, std::size_t> SectionIndex;
    std::int64_t TotalFrameCount = 0;
    bool HasOpenFrame            = false;

    ETimeUnit TimeUnit = ETimeUnit::Millisecond;

    EMeasurementSink MeasurementSink = EMeasurementSink::None;
    std::string MeasurementFilePath;
    std::function<void(const std::string &)> MeasurementCallback;
    std::vector<MeasurementRecord> MeasurementRecords;
    std::int64_t MeasurementSequence = 0;
    bool ShouldStoreMeasurements     = true;

    // @brief sink 输出专用锁与常开的文件句柄。
    LockT SinkLock;
    std::ofstream MeasurementOutput;
};
} // namespace Detail

/**
 * @brief RAII 计时器，在离开作用域(或调用 stop)时记录该段的耗时。
 * @param ManagerT 决定把耗时记录到哪个 manager 单例。
 * @notice 支持打桩 mark、暂停/恢复 pause/resume 与耗时查询 elapsedNanoseconds。
 */
template<typename ManagerT>
class BenchmarkTimerBase {
public:
    /**
     * @brief 构造计时器并开始计时。
     * @param Name 段名。
     */
    explicit BenchmarkTimerBase(std::string Name)
        : Name(std::move(Name)),
          SegmentStart(Clock::now()),
          WallStart(WallClock::now()),
          LastMarkSteady(SegmentStart),
          LastMarkWall(WallStart),
          Checkpoints(),
          AccumulatedNanoseconds(0),
          IsPaused(false),
          IsActive(true) {
        Checkpoints.reserve(8);
    }

    /**
     * @brief 析构时若仍处于激活状态，则记录本次耗时。
     */
    ~BenchmarkTimerBase() {
        stop();
    }

    BenchmarkTimerBase(BenchmarkTimerBase &&Other) noexcept
        : Name(std::move(Other.Name)),
          SegmentStart(Other.SegmentStart),
          WallStart(Other.WallStart),
          LastMarkSteady(Other.LastMarkSteady),
          LastMarkWall(Other.LastMarkWall),
          Checkpoints(std::move(Other.Checkpoints)),
          AccumulatedNanoseconds(Other.AccumulatedNanoseconds),
          IsPaused(Other.IsPaused),
          IsActive(Other.IsActive) {
        Other.IsActive = false;
    }

    BenchmarkTimerBase &operator=(BenchmarkTimerBase &&Other) noexcept {
        if (this != &Other) {
            stop();

            Name                   = std::move(Other.Name);
            SegmentStart           = Other.SegmentStart;
            WallStart              = Other.WallStart;
            LastMarkSteady         = Other.LastMarkSteady;
            LastMarkWall           = Other.LastMarkWall;
            Checkpoints            = std::move(Other.Checkpoints);
            AccumulatedNanoseconds = Other.AccumulatedNanoseconds;
            IsPaused               = Other.IsPaused;
            IsActive               = Other.IsActive;
            Other.IsActive         = false;
        }
        return *this;
    }

    BenchmarkTimerBase(const BenchmarkTimerBase &) = delete;

    BenchmarkTimerBase &operator=(const BenchmarkTimerBase &) = delete;

    /**
     * @brief 在计时作用域内记录一个命名打桩点。
     * @param CheckpointName 打桩点名。
     * @notice 耗时相对上一个打桩点(或计时起点)；暂停期间调用会被忽略。
     */
    void mark(std::string_view CheckpointName) {
        if (!IsActive || IsPaused) {
            return;
        }

        const Clock::time_point Now     = Clock::now();
        const WallClock::time_point WallNow = WallClock::now();

        CheckpointRecord Record;
        Record.Name               = std::string(CheckpointName);
        Record.StartNanoseconds   = Detail::getEpochNanoseconds(LastMarkWall);
        Record.ElapsedNanoseconds = Detail::getNanosecondsBetween(LastMarkSteady, Now);
        Checkpoints.push_back(std::move(Record));

        LastMarkSteady = Now;
        LastMarkWall   = WallNow;
    }

    /**
     * @brief 暂停计时：此后到 resume 之间的时间不计入耗时。
     */
    void pause() {
        if (IsActive && !IsPaused) {
            AccumulatedNanoseconds += Detail::getNanosecondsBetween(SegmentStart, Clock::now());
            IsPaused = true;
        }
    }

    /**
     * @brief 恢复计时。
     */
    void resume() {
        if (IsActive && IsPaused) {
            SegmentStart = Clock::now();
            IsPaused     = false;
        }
    }

    /**
     * @brief 返回当前累计耗时（纳秒）。
     * @return 累计纳秒数；stop 后返回最终值。
     */
    [[nodiscard]] std::int64_t elapsedNanoseconds() const {
        std::int64_t Total = AccumulatedNanoseconds;
        if (IsActive && !IsPaused) {
            Total += Detail::getNanosecondsBetween(SegmentStart, Clock::now());
        }
        return Total;
    }

    /**
     * @brief 是否仍处于激活（未 stop）状态。
     * @return 激活状态。
     */
    [[nodiscard]] bool isActive() const {
        return IsActive;
    }

    /**
     * @brief 是否处于暂停状态。
     * @return 暂停状态。
     */
    [[nodiscard]] bool isPaused() const {
        return IsPaused;
    }

    /**
     * @brief 提前结束计时并记录耗时。
     * @notice 幂等；析构时自动调用。
     */
    void stop() {
        if (IsActive) {
            if (!IsPaused) {
                AccumulatedNanoseconds += Detail::getNanosecondsBetween(SegmentStart, Clock::now());
            }
            ManagerT::get().recordTime(Name,
                                       AccumulatedNanoseconds,
                                       Detail::getEpochNanoseconds(WallStart),
                                       std::move(Checkpoints));
            IsActive = false;
            IsPaused = false;
        }
    }

private:
    std::string Name;
    Clock::time_point SegmentStart;
    WallClock::time_point WallStart;
    Clock::time_point LastMarkSteady;
    WallClock::time_point LastMarkWall;
    std::vector<CheckpointRecord> Checkpoints;
    std::int64_t AccumulatedNanoseconds = 0;
    bool IsPaused = false;
    bool IsActive = true;
};

namespace Detail{
/**
 * @brief 返回一个在作用域结束时记录的 RAII 计时器。
 * @param Name 段名。
 * @return RAII 计时器。
 */
template<typename LockT>
inline typename BenchmarkManagerBase<LockT>::TimerType
BenchmarkManagerBase<LockT>::measure(const std::string &Name) {
    return TimerType(Name);
}
} // namespace Detail

// @brief 具体单线程 manager：零同步开销。
using BenchmarkManager = Detail::BenchmarkManagerBase<Detail::NoOpLock>;

// @brief 具体线程安全 manager：每个操作由 std::mutex 保护。
using ThreadSafeBenchmarkManager = Detail::BenchmarkManagerBase<std::mutex>;

// @brief 对应的 RAII 计时器。
using BenchmarkTimer           = BenchmarkTimerBase<BenchmarkManager>;
using ThreadSafeBenchmarkTimer = BenchmarkTimerBase<ThreadSafeBenchmarkManager>;

// ---- 命令行入口 ----------------------------------------------------------------

/**
 * @brief 打印 BENCHMARK_MAIN 支持的命令行用法。
 * @param Stream 输出流。
 */
inline void printBenchmarkUsage(std::ostream &Stream) {
    Stream
        << "usage: <program> [options]\n"
        << "  --filter=<pattern>   run benchmarks whose name matches <pattern> (* ? wildcards)\n"
        << "  --list               list matching benchmark names and exit\n"
        << "  --out=<path>         write JSON results to <path>\n"
        << "  --time-unit=<unit>   ns | us | ms | s | min | hour (default ms)\n"
        << "  --min-time-ms=<n>    auto-calibration target per benchmark, ms (default 10)\n"
        << "  --iterations=<n>     fixed iteration count (overrides auto-calibration)\n"
        << "  --repetitions=<n>    repetitions for aggregate statistics (default 1)\n"
        << "  --help               show this help\n";
}

/**
 * @brief 打印基准结果的简表。
 * @param Results 结果列表。
 * @param Unit 时长单位。
 */
inline void printBenchmarkReport(const std::vector<BenchmarkResult> &Results, ETimeUnit Unit) {
    std::printf("[bench] %-40s %12s %14s %14s %14s\n",
                "name", "iterations", "mean", "stddev", "throughput");
    for (const BenchmarkResult &Result: Results) {
        std::printf("[bench] %-40s %12lld %14s %14s %14s\n",
                    Result.Name.c_str(),
                    static_cast<long long>(Result.Iterations),
                    Detail::formatNanoseconds(Result.MeanTimeNanoseconds, Unit).c_str(),
                    Result.HasDistribution
                        ? Detail::formatNanoseconds(Result.StddevTimeNanoseconds, Unit).c_str()
                        : "-",
                    Detail::formatThroughput(Result.ThroughputOpsPerSecond).c_str());
    }
}

/**
 * @brief 基准命令行入口：解析参数、过滤、运行并输出。
 * @param Argc 参数个数。
 * @param Argv 参数列表。
 * @param Defaults 默认配置（命令行参数按项覆盖）。
 * @return 0 成功；1 运行/输出失败或无匹配；2 参数错误。
 * @notice 配合 BENCHMARK_MAIN() 使用，或手动在 main 中调用。
 */
inline int runMain(int Argc, char *Argv[], const BenchmarkOptions &Defaults = BenchmarkOptions()) {
    BenchmarkOptions Options = Detail::sanitizeOptions(Defaults);
    std::string Filter;
    std::string OutputPath;
    bool ListOnly = false;

    const auto Fail = [&](const std::string &Message) {
        std::cerr << "benchmark error: " << Message << "\n";
        printBenchmarkUsage(std::cerr);
        return 2;
    };

    for (int I = 1; I < Argc; ++I) {
        const std::string_view Arg = Argv[I];
        const auto TakeValue = [&](std::string_view Flag) -> std::optional<std::string> {
            const std::string Prefix = std::string(Flag) + "=";
            if (Arg == Flag) {
                if (I + 1 >= Argc || Argv[I + 1][0] == '-') {
                    return std::nullopt;
                }
                return std::string(Argv[++I]);
            }
            if (Arg.starts_with(Prefix)) {
                return std::string(Arg.substr(Prefix.size()));
            }
            return std::nullopt;
        };

        if (Arg == "--list" || Arg == "-l") {
            ListOnly = true;
        }
        else if (Arg == "--help" || Arg == "-h") {
            printBenchmarkUsage(std::cout);
            return 0;
        }
        else if (const auto FilterValue = TakeValue("--filter")) {
            Filter = *FilterValue;
        }
        else if (const auto OutValue = TakeValue("--out")) {
            OutputPath = *OutValue;
        }
        else if (const auto UnitValue = TakeValue("--time-unit")) {
            const std::optional<ETimeUnit> Unit = Detail::parseTimeUnit(*UnitValue);
            if (!Unit) {
                return Fail("unknown time unit: " + *UnitValue);
            }
            Options.TimeUnit = *Unit;
        }
        else if (const auto MinTimeValue = TakeValue("--min-time-ms")) {
            const std::optional<std::int64_t> Parsed = Detail::parseInteger(*MinTimeValue);
            if (!Parsed || *Parsed < 1) {
                return Fail("invalid --min-time-ms: " + *MinTimeValue);
            }
            Options.TargetTotalNanoseconds = *Parsed * 1000000LL;
        }
        else if (const auto IterationsValue = TakeValue("--iterations")) {
            const std::optional<std::int64_t> Parsed = Detail::parseInteger(*IterationsValue);
            if (!Parsed || *Parsed < 0) {
                return Fail("invalid --iterations: " + *IterationsValue);
            }
            Options.Iterations = *Parsed;
        }
        else if (const auto RepetitionsValue = TakeValue("--repetitions")) {
            const std::optional<std::int64_t> Parsed = Detail::parseInteger(*RepetitionsValue);
            if (!Parsed || *Parsed < 1) {
                return Fail("invalid --repetitions: " + *RepetitionsValue);
            }
            Options.Repetitions = *Parsed;
        }
        else {
            return Fail("unknown argument: " + std::string(Arg));
        }
    }

    std::vector<std::string> Names;
    for (const Detail::BenchmarkEntry &Entry: Detail::getRegistry()) {
        if (Filter.empty() || Detail::wildcardMatch(Filter, Entry.Name)) {
            Names.push_back(Entry.Name);
        }
    }
    if (Names.empty()) {
        std::cerr << "benchmark error: no benchmark matches filter \"" << Filter << "\"\n";
        return 1;
    }
    if (ListOnly) {
        for (const std::string &Name: Names) {
            std::cout << Name << "\n";
        }
        return 0;
    }

    const std::vector<BenchmarkResult> Results = runAll(Options, Filter);
    printBenchmarkReport(Results, Options.TimeUnit);

    if (!OutputPath.empty()) {
        BM_TRY {
            writeJson(OutputPath, Results, Options);
        }
        BM_CATCH (Exception) {
            std::cerr << "benchmark error: " << Exception.what() << "\n";
            return 1;
        }
        std::cout << "[bench] results written to: " << OutputPath << "\n";
    }
    return 0;
}

} // namespace Bm

// @brief 宏拼接辅助。
#define BM_CONCAT_INNER(Left, Right) Left##Right
#define BM_CONCAT(Left, Right) BM_CONCAT_INNER(Left, Right)

// @brief 注册名为 "Function" 的基准函数。
// @notice 放在命名空间作用域，每行一个。
#define BENCHMARK(Function) \
    static ::Bm::Detail::BenchmarkRegistrar BM_CONCAT(BmBenchmarkRegistrar_, __LINE__)(#Function, &Function)

// @brief 以显式名字注册基准函数。
#define BENCHMARK_NAME(Name, Function) \
    static ::Bm::Detail::BenchmarkRegistrar BM_CONCAT(BmBenchmarkRegistrar_, __LINE__)(Name, &Function)

// @brief 以 "Function/Name" 注册带参基准（lambda 捕获传入参数）。
// @code BENCHMARK_CAPTURE(benchScale, x10, 10);
#define BENCHMARK_CAPTURE(Function, CapturedName, ...) \
    static ::Bm::Detail::BenchmarkRegistrar BM_CONCAT(BmBenchmarkRegistrar_, __LINE__)( \
        #Function "/" #CapturedName, [__VA_ARGS__]() { Function(__VA_ARGS__); })

// @brief 以 "Fixture/Method" 注册 fixture 基准：SetUp/TearDown 在每次被测调用
//        前后执行（适配 void() 模型，与每调用自建数据的语义一致）。
// @code BENCHMARK_F(MyFixture, Run);
#define BENCHMARK_F(Fixture, Method) \
    static ::Bm::Detail::BenchmarkRegistrar BM_CONCAT(BmBenchmarkRegistrar_, __LINE__)( \
        #Fixture "/" #Method, \
        [] { Fixture Instance{}; Instance.SetUp(); Instance.Method(); Instance.TearDown(); })

// @brief 测量所在作用域(单线程 manager)。
#define BM_SCOPED_TIMER(Name) \
    ::Bm::BenchmarkTimer BM_CONCAT(BmTimer_, __LINE__)(Name)

// @brief 测量所在作用域(线程安全 manager)。
#define BM_SCOPED_TIMER_THREAD_SAFE(Name) \
    ::Bm::ThreadSafeBenchmarkTimer BM_CONCAT(BmTimerTs_, __LINE__)(Name)

// @brief 生成 main：解析 --filter/--list/--out/--time-unit/--min-time-ms/
//        --iterations/--repetitions/--help 并运行所有匹配基准。
#define BENCHMARK_MAIN() \
    int main(int Argc, char *Argv[]) { return ::Bm::runMain(Argc, Argv); }

#endif // BM_BENCHMARK_HPP
