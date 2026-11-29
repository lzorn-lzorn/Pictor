# infra 字符串库：UTF 编码机制、设定与转换规则

> 本文档是 `src/infra/string` 的编码层规格说明，与实现一一对应。
> 对应实现：[Unicode.hpp](Unicode.hpp)、[CodePointIterator.hpp](CodePointIterator.hpp)、
> [Transcode.hpp](Transcode.hpp)、[BasicString.hpp](BasicString.hpp)、
> [StringView.hpp](StringView.hpp)。重表数据（分类/大小写/规范化）基于
> **Unicode 15.1.0**，经 [unicode_tables/](unicode_tables/) 生成，不属本文范围。

---

## 1. 设计立场与核心设定

| # | 设定 | 说明 |
|:--|:--|:--|
| S1 | **存储层只见 code unit** | `BasicString<CharType>` 不知道自己是 UTF-*；编码语义只存在于视图/边界层 |
| S2 | **三种存储宽度** | `char` = UTF-8（引擎主串 `U8String`）、`char16_t` = UTF-16、`char32_t` = UTF-32 |
| S3 | **size() 是 code unit 数** | 与 `std::string` 惯例一致；UTF-8 的 `size()` 是字节数，码点数经 `chars()` O(n) 计算 |
| S4 | **恒空终止** | 任何时刻 `data()[size()] == CharType(0)`；内容本身可含 `'\0'`，一切操作以 size 为准 |
| S5 | **内部恒合法（Well-Formed）** | 库内部构造/算法假设输入合法；**合法性校验只在边界发生一次**（文件/网络/脚本入口） |
| S6 | **边界校验有严格语义** | `isValidUtf8/isValidUtf16` 为严格校验；转码提供 Strict（失败定位）与 Replace（U+FFFD）双策略 |
| S7 | **替换码点 U+FFFD** | 宽松解码中每个非法输入单元被替换为 `U+FFFD`（`unicode::ReplacementCodePoint`） |
| S8 | **平台小端** | 24 字节三态布局仅支持小端（大端 `#error`）；UTF-16/32 内存序为本机序 |
| S9 | **无 char8_t / wchar_t** | C++11 底线：char8_t 不存在；wchar_t 平台语义漂移，一律经 `char16_t` + 显式转换 |
| S10 | **非目标** | 不提供 WTF-8（代理透传）、不自动剥离 BOM、不做 locale 相关转换 |

---

## 2. 编码结构

### 2.1 UTF-8（1–4 字节）

| 码点范围 | 字节布局 | 字节数 |
|:--|:--|:--|
| U+0000 – U+007F | `0xxxxxxx` | 1 |
| U+0080 – U+07FF | `110xxxxx 10xxxxxx` | 2 |
| U+0800 – U+FFFF | `1110xxxx 10xxxxxx 10xxxxxx` | 3 |
| U+10000 – U+10FFFF | `11110xxx 10xxxxxx 10xxxxxx 10xxxxxx` | 4 |

**严格合法性规则（`unicode::isValidUtf8` 的判定全集）**：

1. 后续字节必须是 `10xxxxxx`（`isUtf8Continuation`）；
2. 序列不得截断（结尾处单元不足）；
3. **过长编码禁止**：2 字节起点必须 ≥ U+0080、3 字节 ≥ U+0800、4 字节 ≥ U+10000；
4. 代理区禁止：解码结果不得落在 U+D800–U+DFFF；
5. 上界禁止：结果 ≤ U+10FFFF。

典型非法序列：

| 字节序列 | 违规 |
|:--|:--|
| `C0 80` | 过长编码（2 字节表 U+0000） |
| `ED A0 80` | 代理区（U+D800） |
| `F4 90 80 80` | 超上界（U+110000） |
| `E4 B8` | 截断 |
| `E4 28 A1` | 非法后续字节 |

### 2.2 UTF-16（1–2 单元，代理对）

- U+0000 – U+FFFF 除代理区：单单元；
- U+10000 – U+10FFFF：代理对 `[高代理 D800–DBFF][低代理 DC00–DFFF]`：
  `CodePoint = 0x10000 + ((High − 0xD800) << 10) + (Low − 0xDC00)`；
- **严格合法性（`isValidUtf16`）**：高代理后必须紧跟低代理；孤立低代理非法；
- 未配对代理属于非法输入（S5 下库内部不产生）。

### 2.3 UTF-32（单单元）

- 一单元一码点；合法域 `[0, 0x10FFFF] \ [0xD800, 0xDFFF]`；
- 库内 `char32_t` 序列恒在合法域内（边界校验保证）。

### 2.4 BOM 与端序

| 字节序 | UTF-8 | UTF-16 | UTF-32 |
|:--|:--|:--|:--|
| BOM | `EF BB BF` | LE `FF FE` / BE `FE FF` | LE `FF FE 00 00` / BE `00 00 FE FF` |
| 库内存序 | 无端序概念 | 本机序（小端平台即 LE） | 同左 |

库**不做**隐式端序转换：`detectEncoding` 只负责识别，端序归一的字节级转换由使用方在边界完成。

---

## 3. 库内实现映射

### 3.1 原语层（[Unicode.hpp](Unicode.hpp)，无分配、noexcept）

| 设施 | 说明 |
|:--|:--|
| `utf8UnitCount / utf16UnitCount` | 首单元 → 序列长度（**假设输入合法**） |
| `decodeUtf8 / decodeUtf16` | 单码点解码（假设合法；UTF-16 高代理后须有低代理） |
| `encodeUtf8 / encodeUtf16` | 单码点编码（输入须合法） |
| `isValidUtf8 / isValidUtf16` | 严格校验（§2 规则全集），边界层唯一校验入口 |
| `Decoder<CharType> / Encoder<CharType> / Advance<CharType>` | 按字符类型分派解码/编码/前进回退（供迭代器与算法复用） |
| `isHighSurrogate / isLowSurrogate / isSurrogate` | 代理判定 |
| `isWhitespace` | Unicode 空白表（与 Python `isspace` 一致，无 locale） |
| `codepointsEqual / codepointsCompare` | 跨编码码点比较（解码比较，不转码不分配） |
| `ReplacementCodePoint` | `0xFFFD` |

### 3.2 视图层（[CodePointIterator.hpp](CodePointIterator.hpp)）

`chars()` 的迭代器分类是诚实的代价声明：

| 存储 | 分类 | 解码代价 |
|:--|:--|:--|
| `char32_t` | 随机访问 | 零解码 |
| `char16_t` | 双向 | 代理对折叠（前瞻/回看 ≤ 2 单元） |
| `char` | 双向 | 变长解码（`++/--` 均 O(1) 有界） |

迭代器持有 `{Begin, Current, End}` 三指针，`operator*` 惰性解码、`codeUnitIndex()`
给出字节偏移（报错定位用）。`BasicStringView::isAscii()`（全单元 < 0x80）是重表路径的通用快开关。

### 3.3 转码层（[Transcode.hpp](Transcode.hpp)）

| 设施 | 说明 |
|:--|:--|
| `EOnInvalid { Strict, Replace }` | 非法输入策略 |
| `EConvResult { Ok, OutputTooSmall, InvalidInput }` | 结果码（`OutputTooSmall` 为契约占位） |
| `decodeChecked{Utf8,Utf16,Utf32}` | 逐码点结构校验 + 策略（Replace 时替换并跳过 1 个输入单元） |
| `decodeChecked<FromCharType>` | 分派器（主模板对不支持的字符类型 `static_assert` 编译期报错） |
| `transcode<From,To>` | 通用两遍式转码 |
| `doUTF8ToUTF16 / doUTF8ToUTF32 / doUTF16ToUTF8 / doUTF16ToUTF32 / doUTF32ToUTF8 / doUTF32ToUTF16` | 六向物化包装（返回拥有字符串） |
| `EEncoding { Utf8, Utf16Le, Utf16Be, Utf32Le, Utf32Be, Unknown }` | 检测结果 |
| `detectEncoding` | BOM → UTF-8 合法性 → 零字节分布启发式 |

---

## 4. 转码机制与规则

### 4.1 两遍式契约（禁止边写边扩容）

```
第一遍: transcode(..., Out = nullptr, ...)   → 返回所需目标单元数(不含空终止)
分配:   调用方按返回值一次性分配(或 Out.resize)
第二遍: transcode(..., Out, ...)             → 写满; 契约要求容量 ≥ 预检值
```

库感知不到输出容量，两遍间的容量承诺由调用方遵守；`do*` 包装函数内部即按此模式执行。

### 4.2 六向转换与单元数变化

| 转换 | 单元数规则 | 非法输入 |
|:--|:--|:--|
| UTF-8 → UTF-16 | ASCII 1→1；2 字节→1；3 字节→1；4 字节→2 | Strict 报错 / Replace U+FFFD |
| UTF-8 → UTF-32 | 1→1 | 同上 |
| UTF-16 → UTF-8 | 单单元→1/2/3；代理对→4 | 孤立代理：Strict 报错 / Replace 替换 |
| UTF-16 → UTF-32 | 单单元→1；代理对→1 | 同上 |
| UTF-32 → UTF-8 | 1→1/2/3/4 | 代理/超界：Strict 报错 / Replace 替换 |
| UTF-32 → UTF-16 | 1→1 或 2 | 同上 |

示例：

```
"中" U+4E2D  → UTF-8 E4 B8 AD; UTF-16 4E 2D(LE); UTF-32 2D 4E 00 00(LE)
"😀" U+1F600 → UTF-8 F0 9F 98 80; UTF-16 D83D DE00(LE)
"ß" U+00DF  → UTF-8 C3 9F; UTF-16 DF 00(LE)
```

### 4.3 非法输入语义

| 策略 | 行为 | 出参 |
|:--|:--|:--|
| `Strict` | 首个非法处停止，返回已写出单元数 | `Result = InvalidInput`，`FirstInvalid` = 非法输入单元偏移 |
| `Replace` | 非法处写入 U+FFFD 并**跳过 1 个输入单元**，继续 | `Result = Ok` |

关键细节：Replace 按"单元"而非"码点"跳过——`E4 28 A1` 中 `E4` 被替换后从 `28` 继续
（`28`、`A1` 各自合法，结果是 `U+FFFD '(' '¡'`）；错误修复从不出错域。

### 4.4 检测规则（`detectEncoding`，边界兜底）

1. `EF BB BF` → UTF-8；2. `FF FE 00 00` → UTF-32LE；3. `00 00 FE FF` → UTF-32BE；
4. `FF FE` → UTF-16LE；5. `FE FF` → UTF-16BE；6. 整体合法 UTF-8 → UTF-8；
7. 前 64 字节零字节分布（奇数位密集 → UTF-16LE，偶数位密集 → UTF-16BE）；
8. 其余 → `Unknown`。

文档约定：协议/文件格式自带编码声明时应直接采用，不依赖启发式猜测。

---

## 5. 边界与调试约定

| 约定 | 内容 |
|:--|:--|
| 校验入口 | 资源/网络入口先 `detectEncoding`，再 `isValidUtf8/16`（或直接 Strict 转码），此后构造的视图/字符串恒合法（S5） |
| 迭代器假设 | `chars()`/算法层不解码校验（合法性已在边界保证），debug 断言可加在视图构造处 |
| 与驻留/哈希的关系 | `InternTable` 以 UTF-8 字节为键（FNV-1a 原始字节哈希，与视图哈希对 char 严格一致）；驻留内容合法性同样由边界保证 |
| 大端平台 | 24 字节布局 `#error`；编码原语（decode/encode/校验）端序无关，可直接复用 |
| 数值解析 | 与编码无关：`parseInt/parseFloat` 仅接受 ASCII 数字字面量（UTF-8 是 ASCII 超集，任何编码下数字字节相同） |

---

## 6. 变更与对照

| 主题 | 决策 | 理由 |
|:--|:--|:--|
| 主编码 | UTF-8（`U8String`） | 与 std/C 生态零转换互操作，ASCII 快路径天然成立 |
| 校验位置 | 仅边界 | 热路径零校验开销（S5） |
| 无 WTF-8 | 不提供代理透传 | 内部不变量简化为"恒合法" |
| 无自动 BOM 剥离 | 检测与剥离分离 | 转码函数语义单一（纯转码） |
| 重表版本 | Unicode 15.1.0 | 与生成器/表文件版本字符串一致 |
