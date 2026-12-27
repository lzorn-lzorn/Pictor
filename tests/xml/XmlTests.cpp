// XmlTests.cpp — infra/xml 模块契约测试(pugixml 私有封装).
//
// 覆盖:
//   (a) 内存解析 + 节点/属性/文本读取(span 与 string_view 两个入口);
//   (b) loadFromFile / saveToFile 往返(临时目录)与文件错误上下文;
//   (c) 缺失子节点/属性返回 nullopt; 错误消息含 XPath 式上下文路径;
//   (d) 属性严格类型转换 asInt64/asDouble/asBool/asString 与错误格式;
//   (e) children()/attributes()/xpath() 范围: range-for / views::filter;
//   (f) 共享所有权: XmlDocument 析构后节点/属性/范围仍有效;
//   (g) 程序化构建(appendChild/appendAttribute/setText)+ 序列化往返。

#include "TestHarness.hpp"

#include <infra/xml/Xml.hpp>

#include <filesystem>
#include <fstream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

using namespace infra::xml;

namespace {

char const* const GPlayerXml = R"(<?xml version="1.0"?>
<root>
    <player name="Knight" level="7">
        <hp>42</hp>
        <mp>12.5</mp>
    </player>
</root>
)";

char const* const GItemsXml = R"(<inventory>
    <item id="1">sword</item>
    <item id="2">shield</item>
    <note>hello</note>
    <item id="3">potion</item>
</inventory>
)";

char const* const GConvertXml = R"(<root>
    <item id="1" hp="42" dmg="3.5" flag="true" label="knight" neg="-7"/>
    <item id="2" hp="abc"/>
    <item id="3" hp="99999999999999999999"/>
</root>
)";

/** @brief 系统临时目录不可写(受限沙箱/ACL)时回退到工作目录相对路径. */
[[nodiscard]] std::string makeTempDir(char const* Name)
{
    std::filesystem::path Path =
        std::filesystem::temp_directory_path() / "pictor_xml_tests" / Name;
    try {
        std::filesystem::remove_all(Path);
        std::filesystem::create_directories(Path);
    } catch (std::filesystem::filesystem_error const&) {
        Path = std::filesystem::current_path() / "xml_tests_tmp" / Name;
        std::filesystem::remove_all(Path);
        std::filesystem::create_directories(Path);
    }
    return Path.string();
}

[[nodiscard]] bool contains(std::string_view Haystack, std::string_view Needle)
{
    return Haystack.find(Needle) != std::string_view::npos;
}

} // namespace

// (a) 内存解析: 读取节点/属性/文本.
TEST_CASE(ParseFromMemoryAndReadNodes)
{
    // span 入口
    std::string const Bytes(GPlayerXml);
    auto FromSpan = XmlDocument::loadFromMemory(
        std::span<char const>(Bytes.data(), Bytes.size()));
    REQUIRE(FromSpan.has_value());
    // string_view 入口
    auto FromView = XmlDocument::loadFromMemory(std::string_view(GPlayerXml));
    REQUIRE(FromView.has_value());

    XmlDocument Doc = std::move(*FromSpan);
    XmlNode Root = Doc.root();
    REQUIRE(Root);
    CHECK_EQ(Root.name(), std::string_view("root"));

    XmlNode Player = Root.findChild("player").value();
    CHECK(Player);
    CHECK_EQ(Player.name(), std::string_view("player"));
    CHECK_EQ(Player.findAttribute("name")->value(), std::string_view("Knight"));
    CHECK_EQ(Player.findAttribute("level")->asInt64().value(), int64_t(7));

    XmlNode Hp = Player.findChild("hp").value();
    CHECK_EQ(Hp.text(), std::string_view("42"));
    CHECK_EQ(Player.findChild("mp").value().text(), std::string_view("12.5"));

    // 路径诊断: 同名兄弟带序号
    CHECK_EQ(Hp.path(), std::string("/root/player/hp"));
    CHECK(!Doc.isNull());
    CHECK(static_cast<bool>(Doc));
}

// (b) 文件往返 + 文件错误上下文.
TEST_CASE(LoadSaveFileRoundtrip)
{
    std::string const Dir = makeTempDir("roundtrip");
    std::string const InPath = Dir + "/input.xml";
    std::string const OutPath = Dir + "/output.xml";
    {
        std::ofstream Stream(InPath, std::ios::binary);
        Stream << GPlayerXml;
    }

    auto Loaded = XmlDocument::loadFromFile(InPath);
    REQUIRE(Loaded.has_value());
    XmlDocument Doc = std::move(*Loaded);

    // 修改后另存
    Doc.root().findChild("player").value().setAttribute("level", "99");
    auto Saved = Doc.saveToFile(OutPath);
    REQUIRE(Saved.has_value());

    auto Reloaded = XmlDocument::loadFromFile(OutPath);
    REQUIRE(Reloaded.has_value());
    CHECK_EQ(Reloaded->root().findChild("player").value()
                 .findAttribute("level").value().asInt64().value(),
             int64_t(99));
    CHECK_EQ(Reloaded->root().findChild("player").value()
                 .findAttribute("name").value().value(),
             std::string_view("Knight"));

    // 缺失文件: 错误 Location == 路径, Message 含路径
    auto Missing = XmlDocument::loadFromFile(Dir + "/no_such_file.xml");
    REQUIRE(!Missing.has_value());
    CHECK_EQ(Missing.error().location(), Dir + "/no_such_file.xml");
    CHECK(contains(Missing.error().message(), "no_such_file.xml"));
    CHECK(contains(Missing.error().message(), "failed to load"));
}

// (c) 缺失子节点/属性返回 nullopt; 错误消息带上下文路径.
TEST_CASE(MissingChildAndAttribute)
{
    auto Loaded = XmlDocument::loadFromMemory(std::string_view(GPlayerXml));
    REQUIRE(Loaded.has_value());
    XmlDocument Doc = std::move(*Loaded);
    XmlNode Root = Doc.root();
    XmlNode Player = Root.findChild("player").value();

    CHECK(!Root.findChild("does_not_exist").has_value());
    CHECK(!Root.findAttribute("does_not_exist").has_value());
    CHECK(!Player.findChild("does_not_exist").has_value());
    CHECK(Root.findFirstChild().has_value());
    CHECK(!Player.findNextSibling("player").has_value());
    CHECK(!Player.findNextSibling().has_value());   // root 下仅 player 一个子节点
    CHECK(Player.findParent().has_value());
    CHECK_EQ(Player.findParent().value().name(), std::string_view("root"));  // 父 = root
    CHECK_EQ(Root.findParent().value().name(), std::string_view(""));        // 根元素父 = 文档节点(无名)

    // 语法错误: 消息含来源标签
    auto Bad = XmlDocument::loadFromMemory(std::string_view("<root><unclosed></root>"));
    REQUIRE(!Bad.has_value());
    CHECK(contains(Bad.error().message(), "<memory>"));
    CHECK(contains(Bad.error().message(), "offset"));
    CHECK_EQ(Bad.error().location(), std::string_view(""));

    // 空输入: 无文档元素
    auto Empty = XmlDocument::loadFromMemory(std::string_view(""));
    REQUIRE(!Empty.has_value());
    CHECK(contains(Empty.error().message(), "<memory>"));

    // 非法 XPath: 错误含查询文本与上下文路径
    auto BadXPath = Root.xpath("//[invalid");
    REQUIRE(!BadXPath.has_value());
    CHECK(contains(BadXPath.error().message(), "//[invalid"));
    CHECK(contains(BadXPath.error().message(), "/root"));
    CHECK_EQ(BadXPath.error().location(), std::string_view("<memory>"));
}

// (d) 属性严格类型转换与错误格式.
TEST_CASE(AttributeValueConversions)
{
    auto Loaded = XmlDocument::loadFromMemory(std::string_view(GConvertXml));
    REQUIRE(Loaded.has_value());
    XmlDocument Doc = std::move(*Loaded);
    XmlNode Root = Doc.root();
    XmlNode First = Root.findChild("item").value();

    XmlAttribute Hp = First.findAttribute("hp").value();
    CHECK_EQ(Hp.name(), std::string_view("hp"));
    CHECK_EQ(Hp.value(), std::string_view("42"));
    CHECK_EQ(Hp.asString(), std::string("42"));
    CHECK_EQ(Hp.asInt64().value(), int64_t(42));
    CHECK_EQ(Hp.asDouble().value(), 42.0);
    CHECK(!Hp.asBool().has_value());   // "42" 不是合法布尔

    CHECK_EQ(First.findAttribute("dmg")->asDouble().value(), 3.5);
    CHECK(!First.findAttribute("dmg")->asInt64().has_value());
    CHECK_EQ(First.findAttribute("flag")->asBool().value(), true);
    CHECK_EQ(First.findAttribute("label")->asString(), std::string("knight"));
    CHECK_EQ(First.findAttribute("neg")->asInt64().value(), int64_t(-7));

    // 错误格式: 消息含 XPath 式上下文 /root/item[2]/hp 与原始值
    XmlNode Second = First.findNextSibling("item").value();
    XmlAttribute BadHp = Second.findAttribute("hp").value();
    auto BadInt = BadHp.asInt64();
    REQUIRE(!BadInt.has_value());
    CHECK(contains(BadInt.error().message(), "/root/item[2]/hp"));
    CHECK(contains(BadInt.error().message(), "'hp'"));
    CHECK(contains(BadInt.error().message(), "abc"));
    CHECK(contains(BadInt.error().message(), "int64"));
    CHECK_EQ(BadInt.error().location(), std::string_view("<memory>"));
    CHECK(!BadHp.asDouble().has_value());
    CHECK(!BadHp.asBool().has_value());

    // 溢出: from_chars 报出结果越界
    XmlNode Third = Second.findNextSibling("item").value();
    CHECK(!Third.findAttribute("hp")->asInt64().has_value());

    // 空属性: isNull / 转换报错 / asString 空串
    XmlAttribute NullAttr;
    CHECK(NullAttr.isNull());
    CHECK(!static_cast<bool>(NullAttr));
    CHECK(!NullAttr.asInt64().has_value());
    CHECK_EQ(NullAttr.asString(), std::string(""));
    CHECK_EQ(NullAttr.value(), std::string_view(""));

    // setValue 修改后转换可见
    BadHp.setValue("100");
    CHECK_EQ(BadHp.asInt64().value(), int64_t(100));
}

// (e) 范围: range-for / size / operator[] / views::filter.
TEST_CASE(RangesAndViewsFilter)
{
    auto Loaded = XmlDocument::loadFromMemory(std::string_view(GItemsXml));
    REQUIRE(Loaded.has_value());
    XmlDocument Doc = std::move(*Loaded);
    XmlNode Root = Doc.root();

    // children(Name) 过滤 + 全部
    XmlNodeRange Items = Root.children("item");
    CHECK_EQ(Items.size(), 3u);
    CHECK(!Items.empty());
    CHECK_EQ(Root.children().size(), 4u);
    CHECK_EQ(Items[0].text(), std::string_view("sword"));
    CHECK_EQ(Items[1].text(), std::string_view("shield"));
    CHECK_EQ(Items[2].text(), std::string_view("potion"));
    CHECK(Items[3].isNull());   // 越界 → 空节点
    CHECK(Items[0].findAttribute("id")->asInt64().value() == int64_t(1));

    // 双向迭代: 从末端回退
    auto It = Items.end();
    --It;
    CHECK_EQ((*It).text(), std::string_view("potion"));

    size_t Seen = 0;
    for (XmlNode const& Item : Items) {
        CHECK(Item);
        ++Seen;
    }
    CHECK_EQ(Seen, 3u);

    // views::filter: id 为奇数的 item
    auto OddItems = Items | std::ranges::views::filter([](XmlNode const& Item) {
        return Item.findAttribute("id")->asInt64().value() % 2 != 0;
    });
    size_t OddCount = 0;
    for (XmlNode const& Item : OddItems) {
        ++OddCount;
        CHECK(Item.findAttribute("id")->asInt64().value() == int64_t(1)
              || Item.findAttribute("id")->asInt64().value() == int64_t(3));
    }
    CHECK_EQ(OddCount, 2u);

    // attributes() 范围
    XmlAttributeRange Attrs = Items[0].attributes();
    CHECK_EQ(Attrs.size(), 1u);
    CHECK(!Attrs.empty());
    CHECK_EQ(Attrs[0].name(), std::string_view("id"));
    CHECK(Attrs[1].isNull());   // 越界 → 空属性
    for (XmlAttribute const& Attr : Attrs) {
        CHECK_EQ(Attr.name(), std::string_view("id"));
        CHECK_EQ(Attr.value(), std::string_view("1"));
    }
    auto IdAttrs = Attrs | std::ranges::views::filter([](XmlAttribute const& Attr) {
        return Attr.name() == "id";
    });
    size_t IdCount = 0;
    for (XmlAttribute const& Attr : IdAttrs) {
        ++IdCount;
        CHECK_EQ(Attr.asInt64().value(), int64_t(1));
    }
    CHECK_EQ(IdCount, 1u);

    // xpath() 范围
    auto Xp = Root.xpath("/inventory/item[@id='2']");
    REQUIRE(Xp.has_value());
    CHECK_EQ(Xp->size(), 1u);
    CHECK(!Xp->empty());
    CHECK_EQ(Xp->operator[](0).text(), std::string_view("shield"));
    CHECK((*Xp)[1].isNull());   // 越界 → 空节点
    size_t XpCount = 0;
    for (XmlNode const& Node : *Xp) {
        ++XpCount;
        CHECK_EQ(Node.name(), std::string_view("item"));
    }
    CHECK_EQ(XpCount, 1u);

    auto AllItems = Root.xpath("/inventory/item");
    REQUIRE(AllItems.has_value());
    auto ExpensiveItems = *AllItems
        | std::ranges::views::filter([](XmlNode const& Item) {
              return Item.findAttribute("id")->asInt64().value_or(0) >= 2;
          });
    size_t ExpensiveCount = 0;
    for (XmlNode const& Item : ExpensiveItems) {
        CHECK(Item);
        ++ExpensiveCount;
    }
    CHECK_EQ(ExpensiveCount, 2u);

    // 空结果集与无匹配查询
    auto None = Root.xpath("/inventory/does_not_exist");
    REQUIRE(None.has_value());
    CHECK(None->empty());
    CHECK_EQ(None->size(), 0u);
    CHECK(None->operator[](0).isNull());

    // 默认构造范围: 空
    XmlNodeRange DefaultRange;
    CHECK(DefaultRange.empty());
    CHECK_EQ(DefaultRange.size(), 0u);
    CHECK(DefaultRange.begin() == DefaultRange.end());
}

// (f) 共享所有权: 文档析构后节点/属性/范围仍有效.
TEST_CASE(NodeSurvivesDocumentDestruction)
{
    XmlNode Root;
    XmlNode Deep;
    XmlAttribute Attr;
    XmlNodeRange Children;
    XmlXPathRange Xp;
    {
        auto Loaded = XmlDocument::loadFromMemory(std::string_view(GPlayerXml));
        REQUIRE(Loaded.has_value());
        XmlDocument Doc = std::move(*Loaded);
        Root = Doc.root();
        Deep = Root.findChild("player").value().findChild("hp").value();
        Attr = Root.findChild("player").value().findAttribute("name").value();
        Children = Root.children("player");
        auto XpResult = Root.xpath("/root/player/hp");
        REQUIRE(XpResult.has_value());
        Xp = std::move(*XpResult);
    }
    // XmlDocument 已析构 —— 视图不悬垂
    CHECK(Root);
    CHECK(Deep);
    CHECK(Attr);
    CHECK_EQ(Root.name(), std::string_view("root"));
    CHECK_EQ(Deep.text(), std::string_view("42"));
    CHECK_EQ(Attr.value(), std::string_view("Knight"));
    CHECK_EQ(Children.size(), 1u);
    CHECK_EQ(Children[0].findChild("mp").value().text(), std::string_view("12.5"));
    CHECK_EQ(Xp.size(), 1u);
    CHECK_EQ(Xp[0].text(), std::string_view("42"));

    // 甚至仍可修改(Owner 持有文档本体)
    Attr.setValue("Wizard");
    CHECK_EQ(Attr.value(), std::string_view("Wizard"));
    Deep.setText("100");
    CHECK_EQ(Deep.text(), std::string_view("100"));
}

// (g) 程序化构建 + 序列化为字符串并回读.
TEST_CASE(BuildDocumentProgrammatically)
{
    auto Base = XmlDocument::loadFromMemory(std::string_view("<root/>"));
    REQUIRE(Base.has_value());
    XmlDocument Doc = std::move(*Base);
    XmlNode Root = Doc.root();
    REQUIRE(Root);

    XmlNode Item = Root.appendChild("item");
    REQUIRE(Item);
    Item.setAttribute("id", "7");
    Item.setText("content");

    XmlAttribute Version = Root.appendAttribute("version");
    REQUIRE(Version);
    Version.setValue("1.0");

    XmlNode Note = Root.appendChild("note");
    Note.setText("hello");

    auto Text = Doc.toText();
    REQUIRE(Text.has_value());
    CHECK(contains(*Text, "<root"));
    CHECK(contains(*Text, "version=\"1.0\""));
    CHECK(contains(*Text, "<item id=\"7\">content</item>"));
    CHECK(contains(*Text, "<note>hello</note>"));

    // 序列化结果可再解析(结构一致)
    auto Parsed = XmlDocument::loadFromMemory(std::string_view(*Text));
    REQUIRE(Parsed.has_value());
    CHECK_EQ(Parsed->root().findChild("item").value().text(),
             std::string_view("content"));
    CHECK_EQ(Parsed->root().findChild("item").value()
                 .findAttribute("id").value().asInt64().value(),
             int64_t(7));
    CHECK_EQ(Parsed->root().findAttribute("version").value().asString(),
             std::string("1.0"));

    // 空文档的错误路径
    XmlDocument NullDoc;
    CHECK(NullDoc.isNull());
    CHECK(!NullDoc.root());
    auto NullText = NullDoc.toText();
    REQUIRE(!NullText.has_value());
    CHECK(contains(NullText.error().message(), "null"));
    auto NullSave = NullDoc.saveToFile(makeTempDir("null") + "/never.xml");
    REQUIRE(!NullSave.has_value());
    CHECK(contains(NullSave.error().message(), "null"));
}
