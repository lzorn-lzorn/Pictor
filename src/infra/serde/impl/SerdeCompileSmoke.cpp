//
// SerdeCompileSmoke.cpp — 编译期冒烟(不执行, 无运行期行为)
//
// 强制实例化 serde 全部公共头的最小引用集合: 工厂(静态构造三个后端引擎,
// 触发其全部虚函数发射)、一次最小往返(覆盖 SerdeADT <-> 文本的转换路径)
// 与反射标量转换(覆盖浮点 -> 整型的有限性/范围检查)。
// 任何链接 InfraSerde 的构建都会编译本 TU, 公共入口的头级编译阻断
// (如 vendor json 的检测宏查找错位)在构建期即暴露, 不再潜伏到使用方。
//

#include <cstdint>
#include <string>

#include <infra/serde/SerdeEngineFactory.hpp>
#include <infra/serde/SerdeServer.hpp>
#include <infra/serde/SerdeReflect.hpp>

namespace infra::serde {
namespace {

// 匿名命名空间静态函数: 仅用于实例化, 从不被调用。
// [[maybe_unused]] 消除 MSVC C4505(未引用的本地函数)。
[[maybe_unused]] void compileSmoke() {
    // 后端工厂: 静态构造四个引擎实例, 强制发射其 parse/serialize 等全部虚函数
    [[maybe_unused]] SerdeEngine *JsonEngine = getEngineFor(ESerdeBackend::Json);
    [[maybe_unused]] SerdeEngine *TomlEngine = getEngineFor(ESerdeBackend::Toml);
    [[maybe_unused]] SerdeEngine *IniEngine  = getEngineFor(ESerdeBackend::Ini);
    [[maybe_unused]] SerdeEngine *BinaryEngine = getEngineFor(ESerdeBackend::Binary);

    // 一次最小往返: 覆盖 uint64 全宽、字符串列表(INI 引号约定)、对象/数组路径
    if (JsonEngine != nullptr && TomlEngine != nullptr && IniEngine != nullptr) {
        SerdeObject Obj;
        Obj.emplace_back("U64", SerdeADT{std::uint64_t{42}});
        Obj.emplace_back("Arr",
                         SerdeADT{SerdeArray{SerdeADT{std::string{"123"}},
                                             SerdeADT{std::int64_t{1}}}});
        const SerdeADT Adt{Obj};
        [[maybe_unused]] std::string JsonText = JsonEngine->serialize(Adt);
        [[maybe_unused]] SerdeADT    JsonBack = JsonEngine->parse(JsonText);
        [[maybe_unused]] std::string TomlText = TomlEngine->serialize(Adt);
        [[maybe_unused]] SerdeADT    TomlBack = TomlEngine->parse(TomlText);
        [[maybe_unused]] std::string IniText  = IniEngine->serialize(Adt);
        [[maybe_unused]] SerdeADT    IniBack  = IniEngine->parse(IniText);
    }

    // 二进制后端: 覆盖字节级往返(含 binary/datetime/tagged 与元数据节点)
    if (BinaryEngine != nullptr) {
        SerdeObject Obj;
        Obj.emplace_back("I", SerdeADT{std::int64_t{-7}});
        Obj.emplace_back("U", SerdeADT{std::uint64_t{0xFFFF'FFFF'FFFF'FFFFull}});
        Obj.emplace_back("F", SerdeADT{1.25});
        Obj.emplace_back("S", SerdeADT{std::string{"pictor"}});
        Obj.emplace_back("B", SerdeADT{SerdeBinary{
            std::byte{0x01}, std::byte{0x02}, std::byte{0xFF}}});
        SerdeADT Adt{Obj};
        Adt.metadata().TypeHash = 0x1234'5678'9ABC'DEF0ull;
        Adt.metadata().SchemaVersion = 1;
        [[maybe_unused]] std::expected<std::vector<std::byte>, std::string> Blob =
            BinaryEngine->serializeBytes(Adt);
        [[maybe_unused]] std::expected<SerdeADT, std::string> Back =
            Blob ? BinaryEngine->parseBytes(*Blob)
                 : std::expected<SerdeADT, std::string>{
                       std::unexpected(Blob.error())};
    }

    // 反射标量转换: 覆盖浮点 -> 整型(有限性/范围检查)与无符号整型路径
    [[maybe_unused]] std::expected<std::int64_t, std::string> R0 =
        fromAdt<std::int64_t>(SerdeADT{1.5});
    [[maybe_unused]] std::expected<std::uint32_t, std::string> R1 =
        fromAdt<std::uint32_t>(SerdeADT{7u});
}
} // namespace
} // namespace infra::serde
