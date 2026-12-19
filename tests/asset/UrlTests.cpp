// UrlTests.cpp — infra::asset::Url 定位器测试.
//
// 覆盖(见 Url.hpp 头注释): scheme 分类(文件/网络/内嵌/未知)、Windows 盘符
// 与反斜杠、路径归一(./..、重复斜杠、不越根)、file 的 '?'/'#' 字面处理、
// http 组件拆分与默认端口省略、host 小写、Canonical 相等与哈希、往返幂等、
// 标准容器集成(std::hash / operator<).

#include "TestFramework.h"

#include <infra/asset/Url.hpp>

#include <set>
#include <unordered_set>

namespace {

using namespace infra::asset;

} // namespace

// ---- 1. 分类: 裸路径 → File; 各 scheme 正确归类 ----
PICTOR_TEST_CASE(UrlParse_ClassifySchemes)
{
    PICTOR_CHECK(Url::parse("/Users/x/a.png").isFile());
    PICTOR_CHECK(Url::parse("relative/a.png").isFile());
    PICTOR_CHECK(Url::parse("http://host/x").isHttp());
    PICTOR_CHECK(Url::parse("https://host/x").isHttp());
    PICTOR_CHECK(Url::parse("https://host/x").scheme() == EUrlScheme::Https);
    PICTOR_CHECK(Url::parse("embedded://white").isEmbedded());
    PICTOR_CHECK(Url::parse("ws://service/x").scheme() == EUrlScheme::Unknown);

    Url const Empty = Url::parse("");
    PICTOR_CHECK(!Empty.isValid());
    PICTOR_CHECK(Empty.scheme() == EUrlScheme::None);
    PICTOR_CHECK(Url{}.scheme() == EUrlScheme::None);
}

// ---- 2. Windows 盘符与反斜杠: 视为文件路径并归一 ----
PICTOR_TEST_CASE(UrlParse_WindowsDriveAndBackslash)
{
    Url const Drive = Url::parse("C:/x/a.png");
    PICTOR_CHECK(Drive.isFile());
    PICTOR_CHECK_EQ(Drive.path(), "C:/x/a.png");

    Url const Backslash = Url::parse("C:\\x\\a.png");
    PICTOR_CHECK(Backslash.isFile());
    PICTOR_CHECK_EQ(Backslash.path(), "C:/x/a.png");
    PICTOR_CHECK_EQ(Backslash.toString(), "file://C:/x/a.png");
}

// ---- 3. http 组件拆分与默认端口省略 ----
PICTOR_TEST_CASE(UrlParse_HttpComponents)
{
    Url const Full = Url::parse("http://host:8080/a/b?x=1#frag");
    PICTOR_CHECK(Full.isHttp());
    PICTOR_CHECK_EQ(Full.host(), "host");
    PICTOR_CHECK_EQ(Full.port(), 8080);
    PICTOR_CHECK_EQ(Full.path(), "/a/b");
    PICTOR_CHECK_EQ(Full.query(), "x=1");
    PICTOR_CHECK_EQ(Full.fragment(), "frag");
    PICTOR_CHECK_EQ(Full.toString(), "http://host:8080/a/b?x=1#frag");

    // 默认端口省略(80/443)
    PICTOR_CHECK_EQ(Url::parse("http://h:80/x").toString(), "http://h/x");
    PICTOR_CHECK_EQ(Url::parse("https://h:443/x").toString(), "https://h/x");
    // 非默认端口保留
    PICTOR_CHECK_EQ(Url::parse("https://h:80/x").toString(), "https://h:80/x");
    // 空路径 → "/"
    PICTOR_CHECK_EQ(Url::parse("http://h").toString(), "http://h/");
    // 非法端口 → 0(视为未给出)
    PICTOR_CHECK_EQ(Url::parse("http://h:notaport/x").toString(), "http://h/x");
}

// ---- 4. http 无主机 → 无效; 原文保留便于诊断 ----
PICTOR_TEST_CASE(UrlParse_HttpWithoutHostIsInvalid)
{
    Url const Bad = Url::parse("http:///x");
    PICTOR_CHECK(!Bad.isValid());
}

// ---- 5. host 小写、scheme 小写(路径大小写不处理) ----
PICTOR_TEST_CASE(UrlParse_HostCaseFolding)
{
    PICTOR_CHECK_EQ(Url::parse("HTTP://HOST/Path").toString(), "http://host/Path");
}

// ---- 6. 路径归一: ./.. 折叠、重复斜杠、不越根 ----
PICTOR_TEST_CASE(UrlNormalize_Path)
{
    PICTOR_CHECK_EQ(Url::fromFile("a/./b/../c").path(), "a/c");
    PICTOR_CHECK_EQ(Url::fromFile("/a//b/").path(), "/a/b");
    PICTOR_CHECK_EQ(Url::fromFile("a/../../b").path(), "../b");    // 相对保留越根
    PICTOR_CHECK_EQ(Url::fromFile("/../a").path(), "/a");          // 绝对不越根
    PICTOR_CHECK_EQ(Url::parse("http://h/a/./b/../c").path(), "/a/c");
}

// ---- 7. file 的 '?'/'#' 是文件名字符(不拆 query/fragment) ----
PICTOR_TEST_CASE(UrlFile_QuestionHashAreLiteral)
{
    Url const File = Url::fromFile("a?b#c.png");
    PICTOR_CHECK_EQ(File.path(), "a?b#c.png");
    PICTOR_CHECK(File.query().empty());
    PICTOR_CHECK(File.fragment().empty());
    PICTOR_CHECK_EQ(File.toString(), "file://a?b#c.png");
    PICTOR_CHECK(Url::parse("file:///a?b").toString() == Url::fromFile("/a?b").toString());
}

// ---- 8. Canonical 相等与哈希一致 ----
PICTOR_TEST_CASE(UrlEquality_CanonicalAndHash)
{
    Url const A = Url::parse("file:///a/./b");
    Url const B = Url::fromFile("/a/b");
    PICTOR_CHECK(A == B);
    PICTOR_CHECK_EQ(A.hash(), B.hash());
    PICTOR_CHECK(A.toString() == B.toString());

    Url const C = Url::parse("http://host/x");
    PICTOR_CHECK(A != C);
    PICTOR_CHECK_NE(A.hash(), C.hash());
}

// ---- 9. 往返幂等: parse(toString) == 自身 ----
PICTOR_TEST_CASE(UrlRoundtrip_ParseToString)
{
    for (std::string_view const Text : {
             "/Users/x/a.png", "C:/x/a.png", "http://host:8080/a/b?x=1#frag",
             "http://h", "https://h:443/x", "embedded://white", "ws://service/x" }) {
        Url const First = Url::parse(Text);
        PICTOR_CHECK(Url::parse(First.toString()) == First);
    }
}

// ---- 10. 标准容器集成(std::hash 特化 + operator<) ----
PICTOR_TEST_CASE(UrlContainer_StdIntegration)
{
    Url const A = Url::fromFile("/a");
    Url const B = Url::fromFile("/a/../a");  // 与 A 等价(".." 消解)
    Url const C = Url::parse("http://h/x");

    std::unordered_set<Url> Unordered;
    Unordered.insert(A);
    Unordered.insert(B);
    Unordered.insert(C);
    PICTOR_CHECK_EQ(Unordered.size(), 2u);   // A/B 去重

    std::set<Url> Ordered;
    Ordered.insert(C);
    Ordered.insert(A);
    PICTOR_CHECK_EQ(Ordered.size(), 2u);
    PICTOR_CHECK(*Ordered.begin() == A);     // "file://..." 字典序在 "http://..." 前
}

// ---- 11. fromHttp / fromEmbedded 构造器 ----
PICTOR_TEST_CASE(UrlFactories_HttpAndEmbedded)
{
    Url const Http = Url::fromHttp("Host", 8080, "a/b", false);
    PICTOR_CHECK_EQ(Http.toString(), "http://host:8080/a/b");

    Url const Secure = Url::fromHttp("Host", 443, "/", true);
    PICTOR_CHECK_EQ(Secure.toString(), "https://host/");

    Url const Embedded = Url::fromEmbedded("ui/white");
    PICTOR_CHECK(Embedded.isEmbedded());
    PICTOR_CHECK_EQ(Embedded.toString(), "embedded://ui/white");
    PICTOR_CHECK(Url::parse("embedded://ui/white") == Embedded);
}

// ---- 12. Unknown scheme: 原文保留、schemeText 可用 ----
PICTOR_TEST_CASE(UrlUnknown_SchemePreserved)
{
    Url const Ws = Url::parse("ws://service/x?token=1");
    PICTOR_CHECK(Ws.scheme() == EUrlScheme::Unknown);
    PICTOR_CHECK_EQ(Ws.schemeText(), "ws");
    PICTOR_CHECK_EQ(Ws.toString(), "ws://service/x?token=1");
    PICTOR_CHECK(Ws.isValid());   // 未知 scheme 仍是合法 Url(自定义协议)
}
