//
// FileWriter.hpp — infra::FileWriter：结构化文本写出器的抽象接口与 JSON 实现
//
// 本文件把 Benchmark.hpp 中"生成文件内容"的写出逻辑抽象为独立模块：
//   * FileWriter —— 纯虚抽象接口，定义结构化写出契约（beginObject/endObject/
//     beginArray/endArray/writeKey/writeString/writeInt/writeUInt/writeDouble/
//     writeBool/writeNull/writeRaw 与 toString/size）；
//   * JsonWriter —— 基于 FileWriter 抽象的具体实现，生成（可选缩进的）合法 JSON。
// 本文件完全自包含（仅依赖标准库头文件），可单独 #include 使用，无需任何
// 项目内其他头文件。以后新增 TOML / XML 等其它写出器时，只需再派生一个
// FileWriter 子类。
//

#ifndef INFRA_FUNCTIONS_FILEWRITER_HPP
#define INFRA_FUNCTIONS_FILEWRITER_HPP
#pragma once

#include <charconv>      // std::to_chars
#include <cmath>         // std::isfinite
#include <cstddef>       // std::size_t
#include <cstdint>       // int64_t / uint64_t
#include <cstdio>        // std::snprintf
#include <string>
#include <string_view>
#include <system_error>  // std::errc
#include <vector>

namespace infra {

namespace detail {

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

} // namespace detail

// ========================================================================== //
// FileWriter —— 结构化文本写出器的抽象接口                                    //
// ========================================================================== //

/**
 * @brief 结构化文本写出器的抽象接口。
 *
 * 定义"把一个结构化文档（对象 / 数组 / 键值 / 标量）逐步写出为文本"的契约，
 * 具体实现负责编码与排版：JsonWriter 输出 JSON，未来可派生 TOML / XML 等。
 * @notice 接口与 Benchmark.hpp 原 JsonWriter 的公开 API 一一对应，因此任何
 *         基于 JsonWriter 的调用点都可以替换为 FileWriter 引用（多态写出）。
 */
class FileWriter {
public:
    virtual ~FileWriter() = default;

    /** @brief 开始一个对象容器（'{'）。 */
    virtual void beginObject() = 0;

    /** @brief 结束当前对象容器（'}'）。 */
    virtual void endObject() = 0;

    /** @brief 开始一个数组容器（'['）。 */
    virtual void beginArray() = 0;

    /** @brief 结束当前数组容器（']'）。 */
    virtual void endArray() = 0;

    /** @brief 写出一个键（其后应跟随一个值）。 */
    virtual void writeKey(std::string_view Key) = 0;

    /** @brief 写出字符串值。 */
    virtual void writeString(std::string_view Value) = 0;

    /** @brief 写出有符号整数值。 */
    virtual void writeInt(std::int64_t Value) = 0;

    /** @brief 写出无符号整数值。 */
    virtual void writeUInt(std::uint64_t Value) = 0;

    /** @brief 写出浮点数值。 */
    virtual void writeDouble(double Value) = 0;

    /** @brief 写出布尔值。 */
    virtual void writeBool(bool Value) = 0;

    /** @brief 写出空值。 */
    virtual void writeNull() = 0;

    /** @brief 写出原样文本（调用方保证其为合法字面量）。 */
    virtual void writeRaw(std::string_view Raw) = 0;

    /**
     * @brief 返回生成的文本。
     * @return 文本副本。
     */
    [[nodiscard]] virtual std::string toString() const = 0;

    /**
     * @brief 返回当前输出长度。
     * @return 字节数。
     */
    [[nodiscard]] virtual std::size_t size() const = 0;
};

// ========================================================================== //
// JsonWriter —— 基于 FileWriter 抽象的具体 JSON 实现                          //
// ========================================================================== //

/**
 * @brief 极简的 JSON 写出器，基于 FileWriter 抽象实现，支持缩进。
 * @notice 采用“尾随逗号 + 关闭容器时去除”策略，稳定生成合法 JSON；
 *         非有限浮点数自动写成 null。所有输出模块共享它。
 */
class JsonWriter : public FileWriter {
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

    void beginObject() override {
        writeValueStart();
        Out += '{';
        Stack.push_back(Frame());
    }

    void endObject() override {
        endContainer('}');
    }

    void beginArray() override {
        writeValueStart();
        Out += '[';
        Stack.push_back(Frame());
    }

    void endArray() override {
        endContainer(']');
    }

    void writeKey(std::string_view Key) override {
        writeNewlineAndIndent();
        Out      += '"' + detail::escapeJson(Key) + "\": ";
        AfterKey = true;
    }

    void writeString(std::string_view Value) override {
        writeValueStart();
        Out += '"' + detail::escapeJson(Value) + '"';
        writeValueEnd();
    }

    void writeInt(std::int64_t Value) override {
        writeValueStart();
        char Buffer[32];
        const auto [Ptr, Ec] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Value);
        Out.append(Buffer, static_cast<std::size_t>(Ec == std::errc() ? Ptr - Buffer : 0));
        writeValueEnd();
    }

    void writeUInt(std::uint64_t Value) override {
        writeValueStart();
        char Buffer[32];
        const auto [Ptr, Ec] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Value);
        Out.append(Buffer, static_cast<std::size_t>(Ec == std::errc() ? Ptr - Buffer : 0));
        writeValueEnd();
    }

    void writeDouble(double Value) override {
        if (!std::isfinite(Value)) {
            writeNull();
            return;
        }
        writeValueStart();
        Out += detail::formatDouble(Value);
        writeValueEnd();
    }

    void writeBool(bool Value) override {
        writeValueStart();
        Out += Value ? "true" : "false";
        writeValueEnd();
    }

    void writeNull() override {
        writeValueStart();
        Out += "null";
        writeValueEnd();
    }

    void writeRaw(std::string_view Raw) override {
        writeValueStart();
        Out += Raw;
        writeValueEnd();
    }

    /**
     * @brief 返回生成的 JSON 字符串。
     * @return JSON 字符串副本。
     */
    [[nodiscard]] std::string toString() const override {
        return Out;
    }

    /**
     * @brief 返回当前输出长度。
     * @return 字节数。
     */
    [[nodiscard]] std::size_t size() const override {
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

} // namespace infra

#endif // INFRA_FUNCTIONS_FILEWRITER_HPP
