//
// Tag.hpp — 唯一持久化标识: 名字(string, 上限 64) 与 uint64 id 一一对应
//
// 设计(方案三: 内容哈希 + 驻留表防碰撞):
//   - Tag 仅 8 字节: id = hashTagToUInt64(名字) = xxHash64(seed = 0), 冻结算法,
//     属档案格式的一部分, 永久冻结(见 infra/math/Hash.hpp 稳定性合同);
//     比较/哈希/存储/序列化全部是整数操作, 零全局状态依赖。
//   - id 是名字内容的纯函数 → 同一名字在任何进程、时刻、存档中 id 恒定;
//     对象落盘再加载后唯一性由确定性直接保证(存档自包含、可跨存档比较)。
//   - TagTable(本文件)提供: 注册防碰撞(不同名字撞同一 id → 显式错误,
//     绝不静默别名)、id → 名字反查、dump/load 随存档持久化(加载时校验
//     id == hashTagToUInt64(名字), 探测哈希版本漂移)。
//   - 名字载体: FixedString<64>(零堆分配); 超长/空名显式拒绝, 绝不静默截断。
//
// 合同:
//   - id 0 保留为无效 Tag; 名字哈希恰为 0(理论不可达)同样落入无效值并被表拒绝;
//   - Tag(名字)/"_tag" 字面量不触表(无锁、constexpr、无静态初始化问题);
//     需要强制一一对应与反查的调用方经 TagTable::internOrFind 注册(加载/初始化期);
//   - 反查是尽力而为(表未收录 → nullopt), 身份正确性不依赖它。
//

#ifndef INFRA_FUNCTIONS_TAG_HPP
#define INFRA_FUNCTIONS_TAG_HPP

#include <concepts>   // std::unsigned_integral / std::same_as
#include <cstddef>    // size_t
#include <cstdint>    // uint8_t / uint32_t / uint64_t
#include <cstdlib>    // std::malloc / std::free
#include <cstring>    // std::memcpy / std::memcmp
#include <deque>
#include <expected>
#include <functional> // std::hash
#include <memory>     // std::destroy_at
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <infra/math/Hash.hpp>
#include <infra/string/detail/FixedString.hpp>

namespace pictor::infra{

// ===========================================================================
// Tag: 8 字节唯一标识
// ===========================================================================

/**
 * @brief Tag 的冻结 id 哈希: xxHash64(seed = 0), 名字 → uint64 纯函数
 * @param Name 名字(UTF-8 字节序列)
 * @return 64 位 id; 空名调用方自行按无效处理(Tag 构造已内置该策略)
 */
constexpr uint64_t hashTagToUInt64(StringView Name) noexcept {
    return hash::xxHash64(Name);
}

/**
 * @brief 唯一持久化标识: 8 字节值语义, 比较/哈希/存储全部退化为整数操作
 * @note 外部以 string 标识(字面量/视图/FixedString 构造), 底层仅持有一个 uint64;
 *       同一名字恒得同一 id, 不同名字(调用方保证唯一)恒得不同 id ——
 *       强制保证经 TagTable::internOrFind 注册实现。
 */
class Tag {
public:
    /** @brief 无效 Tag(id == 0) */
    constexpr Tag() noexcept : Id(0) {
    }

    /**
     * @brief 原始 id 构造(反序列化/加载路径, 零计算)
     * @param InId 无符号整数 id(有符号整型不合法 → 编译期拒绝, 防止静默回绕)
     */
    template<typename I>
        requires(std::unsigned_integral<I> && !std::same_as<I, bool>)
    constexpr explicit Tag(I InId) noexcept : Id(static_cast<uint64_t>(InId)) {
    }

    /** @brief 名字构造: id = tagHash64(名字); 空名或哈希为 0 时得到无效 Tag */
    constexpr explicit Tag(StringView Name) noexcept : Id(computeId(Name)) {
    }

    /** @brief 名字构造(标准库 string_view) */
    Tag(std::string_view Name) noexcept : Id(computeId(StringView(Name.data(), Name.size()))) {
    }

    /** @brief 名字构造(NUL 结尾 C 字符串; nullptr 视为空名 → 无效 Tag) */
    constexpr explicit Tag(const char *Str) noexcept : Id(computeId(StringView(Str))) {
    }

    /** @brief 名字构造(定长字符串 FixedString<N>) */
    template<size_t N>
    constexpr explicit Tag(const FixedString<N, char> &Name) noexcept : Id(computeId(Name.view())) {
    }

    /** @brief 字符串字面量构造(编译期完成哈希) */
    template<size_t N>
    constexpr Tag(const char (&Literal)[N]) noexcept
        : Id(computeId(StringView(Literal, N - 1))) {
    }

    [[nodiscard]] constexpr bool isValid() const noexcept {
        return Id != 0;
    }

    [[nodiscard]] constexpr uint64_t getId() const noexcept {
        return Id;
    }

    [[nodiscard]] constexpr explicit operator uint64_t() const noexcept {
        return Id;
    }

    friend constexpr bool operator==(Tag L, Tag R) noexcept {
        return L.Id == R.Id;
    }

    friend constexpr bool operator!=(Tag L, Tag R) noexcept {
        return L.Id != R.Id;
    }

    friend constexpr bool operator<(Tag L, Tag R) noexcept {
        return L.Id < R.Id;
    }

    friend constexpr bool operator<=(Tag L, Tag R) noexcept {
        return L.Id <= R.Id;
    }

    friend constexpr bool operator>(Tag L, Tag R) noexcept {
        return L.Id > R.Id;
    }

    friend constexpr bool operator>=(Tag L, Tag R) noexcept {
        return L.Id >= R.Id;
    }

private:
    static constexpr uint64_t computeId(StringView Name) noexcept {
        // 空名无效; 名字哈希恰为 0(理论不可达)自然落入保留值 0 → 无效
        return Name.isEmpty() ? 0 : hash::xxHash64(Name);
    }

    uint64_t Id;
};

namespace literals{
/**
 * @brief Tag 字面量: "Saved.Player"_tag → 编译期哈希的 Tag(零运行时成本)
 * @param Text 字面量
 * @param Count 长度(编译器注入)
 */
constexpr Tag operator""_tag(const char *Text, size_t Count) noexcept {
    return Tag(StringView(Text, Count));
}
} // namespace literals

// ===========================================================================
// TagTable: 名字 ↔ Tag 驻留表(防碰撞 + 反查 + 随存档持久化)
// ===========================================================================

/**
 * @brief 全局 Tag 驻留表(非可拷贝; 引擎通常持有单个全局实例)
 *
 * 与 InternTable 的分工: InternTable 是 32 位句柄的通用名字驻留(代次失效,
 * 槽号稳定序列化); TagTable 是 Tag 专用 —— id 即内容哈希, 表只承担:
 *   ① 注册防碰撞(把 2^-64 的概率一一对应升级为强制保证);
 *   ② 反查(路径/日志/显示, 尽力而为);
 *   ③ dump/load 随存档持久化(校验 id 与哈希一致, 探测算法漂移)。
 * 因此无需代次: id 跨存档/跨进程永久有效。
 */
class TagTable {
public:
    /** @brief 名字容量上限(单元数); 超过一律显式拒绝, 绝不静默截断 */
    constexpr static size_t MaxNameLength = 64;

    /** @brief 规范的名字载体: 零堆分配的定长字符串 */
    using NameType = FixedString<MaxNameLength>;

private:
    constexpr static uint32_t DefaultMaxEntryCount = 1u << 20;        // 默认上限 1M 条目
    constexpr static uint32_t HardMaxEntryCount    = (1u << 24) - 1u; // 条目数硬上限
    constexpr static uint32_t ShardCount           = 256;             // id 分片数

    /** @brief 条目: id + 原始名字字节(单块分配, 表独立于调用者分配器) */
    struct Entry {
        uint64_t Id;
        uint8_t NameLength;
        char NameBytes[MaxNameLength];
    };

    struct Shard {
        mutable std::mutex Mutex;
        std::unordered_map<uint64_t, Entry *> Heads;
    };

public:

    /**
     * @brief 构造 Tag 驻留表
     * @param MaxEntryCount 容量上限; 0 或超过硬上限时钳制为硬上限
     */
    explicit TagTable(uint32_t MaxEntryCount = DefaultMaxEntryCount)
        : MaxEntryCount(MaxEntryCount == 0 || MaxEntryCount > HardMaxEntryCount
                             ? HardMaxEntryCount
                             : MaxEntryCount),
          EntryCount(0) {
    }

    ~TagTable() {
        clearUnsafe();
    }

    TagTable(const TagTable &) = delete;

    TagTable &operator=(const TagTable &) = delete;

    /**
     * @brief 驻留或查找: 同一名字恒返回同一 Tag; 不同名字撞同一 id → 显式错误
     * @param Name 名字(UTF-8; ≤ MaxNameLength 单元, 非空)
     * @return 命中的 Tag; 名字非法/哈希碰撞/表满/内存不足返回错误
     * @note 慢路径(哈希 + 可能插入): 仅加载/初始化期调用, 非实时安全
     */
    std::expected<Tag, std::string> internOrFind(StringView Name) {
        if (Name.size() > MaxNameLength) {
            return std::unexpected("TagTable::internOrFind: 名字超过 64 单元上限");
        }
        if (Name.isEmpty()) {
            return std::unexpected("TagTable::internOrFind: 空名字无效");
        }

        const uint64_t Id = hashTagToUInt64(Name);
        if (Id == 0) {
            return std::unexpected(
                "TagTable::internOrFind: 名字哈希落入保留值 0, 一一对应无法保证");
        }

        Shard &Sh = Shards[Id % ShardCount];
        std::lock_guard<std::mutex> Lock(Sh.Mutex);
        const auto It = Sh.Heads.find(Id);
        if (It != Sh.Heads.end()) {
            if (hasSameName(It->second, Name)) {
                return Tag(Id);
            }
            // 不同名字撞同一 id: 一一对应被破坏, 绝不静默别名
            return std::unexpected(
                "TagTable::internOrFind: 哈希碰撞, 不同名字映射到同一 id");
        }

        Entry *NewEntry = makeEntry(Id, Name);
        if (!NewEntry) {
            return std::unexpected("TagTable::internOrFind: 内存不足");
        }
        {
            std::lock_guard<std::mutex> SlotLock(SlotMutex);
            if (EntryCount >= MaxEntryCount) {
                freeEntry(NewEntry);
                return std::unexpected("TagTable::internOrFind: 条目数超过表容量上限");
            }
            AllEntries.push_back(NewEntry);
            ++EntryCount;
        }
        Sh.Heads.emplace(Id, NewEntry);
        return Tag(Id);
    }

    /**
     * @brief 仅查找(不插入): 实时安全
     * @param Name 待查找名字
     * @return 命中 Tag; 未命中返回空(std::nullopt)
     */
    std::optional<Tag> find(StringView Name) const {
        if (Name.size() > MaxNameLength || Name.isEmpty()) {
            return std::nullopt;
        }
        const uint64_t Id = hashTagToUInt64(Name);
        const Shard &Sh   = Shards[Id % ShardCount];
        std::lock_guard<std::mutex> Lock(Sh.Mutex);
        const auto It = Sh.Heads.find(Id);
        if (It == Sh.Heads.end() || !hasSameName(It->second, Name)) {
            return std::nullopt;
        }
        return Tag(Id);
    }

    /**
     * @brief 反查: id → 名字视图(路径/日志/显示用, 尽力而为)
     * @param InTag 待反查 Tag
     * @return 名字视图; 无效 Tag / 表未收录 → 空视图
     */
    std::optional<StringView> findStringOf(Tag InTag) const {
        if (!InTag.isValid()) {
            return std::nullopt;
        }
        const Shard &Sh = Shards[InTag.getId() % ShardCount];
        std::lock_guard<std::mutex> Lock(Sh.Mutex);
        const auto It = Sh.Heads.find(InTag.getId());
        if (It == Sh.Heads.end()) {
            return std::nullopt;
        }
        return StringView(It->second->NameBytes, It->second->NameLength);
    }

    [[nodiscard]] uint32_t getEntryCount() const {
        std::lock_guard<std::mutex> SlotLock(SlotMutex);
        return EntryCount;
    }

    [[nodiscard]] uint32_t getMaxEntryCount() const noexcept {
        return MaxEntryCount;
    }

    /**
     * @brief 序列化全表(小端二进制; 与 Tag 序列化结果同档存储)
     * @param Out 输出缓冲(追加式写入)
     * @return 是否成功(失败仅内存不足, 由 Out 的异常语义承担)
     *
     * 格式:
     *   magic[16] "PICTR-TAG-TABLE-"
     *   uint32 版本 = 1
     *   uint32 条目数
     *   每条目: uint64 id + uint32 名字长度 + 长度字节 UTF-8
     * @note 条目同时携带 id 与名字: load 时校验 id == tagHash64(名字),
     *       哈希算法一旦漂移立刻显式报错(而非静默错乱)。
     */
    bool dump(std::string *Out) const {
        if (!Out) {
            return false;
        }
        std::lock_guard<std::mutex> SlotLock(SlotMutex);
        static const char Magic[16] = {'P', 'I', 'C', 'T', 'R', '-', 'T', 'A',
                                       'G', '-', 'T', 'A', 'B', 'L', 'E', '-'};
        Out->append(Magic, 16);
        appendU32(Out, 1);
        appendU32(Out, EntryCount);
        for (const Entry *E : AllEntries) {
            appendU64(Out, E->Id);
            appendU32(Out, E->NameLength);
            Out->append(E->NameBytes, E->NameLength);
        }
        return true;
    }

    /**
     * @brief 从 dump 输出重建表(逐条校验 id 与名字哈希一致)
     * @param In dump 生成的二进制
     * @param ErrorOut 失败原因(可为 nullptr)
     * @return 是否成功; 失败时表被清空
     * @note 仅初始化期调用, 非线程安全
     */
    bool load(const std::string &In, std::string *ErrorOut) {
        clearUnsafe();
        static const char Magic[16] = {'P', 'I', 'C', 'T', 'R', '-', 'T', 'A',
                                       'G', '-', 'T', 'A', 'B', 'L', 'E', '-'};
        size_t Pos = 0;
        if (In.size() < 16 || std::memcmp(In.data(), Magic, 16) != 0) {
            setError(ErrorOut, "TagTable::load: magic 不匹配");
            return false;
        }
        Pos = 16;
        if (In.size() < Pos + 4 || readU32(In, Pos) != 1) {
            setError(ErrorOut, "TagTable::load: 版本不受支持");
            return false;
        }
        Pos += 4;
        if (In.size() < Pos + 4) {
            setError(ErrorOut, "TagTable::load: 数据截断(条目数)");
            return false;
        }
        const uint32_t Count = readU32(In, Pos);
        Pos += 4;
        if (Count > MaxEntryCount) {
            setError(ErrorOut, "TagTable::load: 条目数超过表容量上限");
            return false;
        }
        for (uint32_t I = 0; I < Count; ++I) {
            if (In.size() < Pos + 12) {
                clearUnsafe();
                setError(ErrorOut, "TagTable::load: 数据截断(条目头)");
                return false;
            }
            const uint64_t Id = readU64(In, Pos);
            Pos += 8;
            const uint32_t NameLength = readU32(In, Pos);
            Pos += 4;
            if (NameLength > MaxNameLength) {
                clearUnsafe();
                setError(ErrorOut, "TagTable::load: 名字超过 64 单元上限");
                return false;
            }
            if (In.size() < Pos + NameLength) {
                clearUnsafe();
                setError(ErrorOut, "TagTable::load: 数据截断(名字内容)");
                return false;
            }
            const StringView Name(In.data() + Pos, NameLength);
            Pos += NameLength;
            if (Id == 0 || hashTagToUInt64(Name) != Id) {
                clearUnsafe();
                setError(ErrorOut, "TagTable::load: id 与名字哈希不一致(哈希版本漂移)");
                return false;
            }
            Shard &Sh = Shards[Id % ShardCount];
            if (Sh.Heads.find(Id) != Sh.Heads.end()) {
                clearUnsafe();
                setError(ErrorOut, "TagTable::load: 重复 id");
                return false;
            }
            Entry *E = makeEntry(Id, Name);
            if (!E) {
                clearUnsafe();
                setError(ErrorOut, "TagTable::load: 内存不足");
                return false;
            }
            Sh.Heads.emplace(Id, E);
            AllEntries.push_back(E);
        }
        EntryCount = Count;
        return true;
    }

private:
    static bool hasSameName(const Entry *E, StringView Name) noexcept {
        return E->NameLength == Name.size() &&
               (E->NameLength == 0 ||
                std::memcmp(E->NameBytes, Name.data(), Name.size()) == 0);
    }

    static Entry *makeEntry(uint64_t Id, StringView Name) {
        // 调用方已保证 Name.size() <= MaxNameLength
        auto *E = static_cast<Entry *>(std::malloc(sizeof(Entry)));
        if (!E) {
            return nullptr;
        }
        E->Id         = Id;
        E->NameLength = static_cast<uint8_t>(Name.size());
        if (Name.size() > 0) {
            std::memcpy(E->NameBytes, Name.data(), Name.size());
        }
        return E;
    }

    static void freeEntry(Entry *E) {
        std::destroy_at(E);
        std::free(E);
    }

    // 仅初始化期/析构使用: 释放全部条目并复位
    void clearUnsafe() {
        for (Entry *E : AllEntries) {
            freeEntry(E);
        }
        AllEntries.clear();
        for (Shard &Sh : Shards) {
            Sh.Heads.clear();
        }
        EntryCount = 0;
    }

    static void appendU32(std::string *Out, uint32_t Value) {
        const char Bytes[4] = {
            static_cast<char>(Value & 0xFFu),
            static_cast<char>((Value >> 8) & 0xFFu),
            static_cast<char>((Value >> 16) & 0xFFu),
            static_cast<char>((Value >> 24) & 0xFFu)
        };
        Out->append(Bytes, 4);
    }

    static void appendU64(std::string *Out, uint64_t Value) {
        const char Bytes[8] = {
            static_cast<char>(Value & 0xFFu),
            static_cast<char>((Value >> 8) & 0xFFu),
            static_cast<char>((Value >> 16) & 0xFFu),
            static_cast<char>((Value >> 24) & 0xFFu),
            static_cast<char>((Value >> 32) & 0xFFu),
            static_cast<char>((Value >> 40) & 0xFFu),
            static_cast<char>((Value >> 48) & 0xFFu),
            static_cast<char>((Value >> 56) & 0xFFu)
        };
        Out->append(Bytes, 8);
    }

    static uint32_t readU32(const std::string &In, size_t Pos) noexcept {
        return static_cast<uint32_t>(static_cast<unsigned char>(In[Pos])) |
               (static_cast<uint32_t>(static_cast<unsigned char>(In[Pos + 1])) << 8) |
               (static_cast<uint32_t>(static_cast<unsigned char>(In[Pos + 2])) << 16) |
               (static_cast<uint32_t>(static_cast<unsigned char>(In[Pos + 3])) << 24);
    }

    static uint64_t readU64(const std::string &In, size_t Pos) noexcept {
        return static_cast<uint64_t>(static_cast<unsigned char>(In[Pos])) |
               (static_cast<uint64_t>(static_cast<unsigned char>(In[Pos + 1])) << 8) |
               (static_cast<uint64_t>(static_cast<unsigned char>(In[Pos + 2])) << 16) |
               (static_cast<uint64_t>(static_cast<unsigned char>(In[Pos + 3])) << 24) |
               (static_cast<uint64_t>(static_cast<unsigned char>(In[Pos + 4])) << 32) |
               (static_cast<uint64_t>(static_cast<unsigned char>(In[Pos + 5])) << 40) |
               (static_cast<uint64_t>(static_cast<unsigned char>(In[Pos + 6])) << 48) |
               (static_cast<uint64_t>(static_cast<unsigned char>(In[Pos + 7])) << 56);
    }

    static void setError(std::string *ErrorOut, const char *Message) {
        if (ErrorOut) {
            *ErrorOut = Message;
        }
    }

    // 分片内的互斥锁在 const 查找路径中也需要加锁 → mutable
    mutable Shard Shards[ShardCount];
    std::deque<Entry *> AllEntries; // push_back 不失效既有元素 → findStringOf 可安全读取
    mutable std::mutex SlotMutex;
    uint32_t MaxEntryCount;
    uint32_t EntryCount; // SlotMutex 保护
};

/**
 * @return 全局 Tag 驻留表(Meyers 单例, 规避静态初始化顺序问题)
 * @note 不要在全局/静态对象初始化期使用(依赖构造顺序); 静态期用 "_tag" 字面量替代
 */
inline TagTable &getGlobalTagTable() {
    static TagTable GGlobalTagTable;
    return GGlobalTagTable;
}

} // namespace pictor::infra

namespace std{
/**
 * @brief std::hash 特化: Tag 的哈希即 id(查找零哈希计算)
 */
template<>
struct hash<pictor::infra::Tag> {
    size_t operator()(pictor::infra::Tag InTag) const noexcept {
        return static_cast<size_t>(InTag.getId());
    }
};
} // namespace std

#endif // INFRA_FUNCTIONS_TAG_HPP
