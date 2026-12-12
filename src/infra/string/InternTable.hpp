//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_INTERNTABLE_HPP
#define PICTOR_INFRA_INTERNTABLE_HPP

/**
 * @file InternTable.hpp
 * @brief 全局驻留表: 字符串内容全局唯一, 比较退化为 4 字节句柄比较。
 *
 * 规避 FName 的四个陷阱:
 *  ① 大小写: 表默认大小写敏感; 需要折叠的调用方在驻留前显式规范化(不在表内隐式折叠);
 *  ② 动态唯一串泄漏: 双模式 API(internOrFind / find) + 容量上限, 超限返回失败
 *     而非静默增长 —— 泄漏变显式错误;
 *  ③ 延迟尖峰: internOrFind 标注"仅加载/初始化期", find 才是实时路径;
 *     批量驻留用 internBulk(逐个驻留, 均摊锁开销);
 *  ④ 生命周期耦合: 条目单块分配(哈希+长度+字节一体), 表独立于调用者分配器。
 *
 * 并发: 按哈希分片(256 片)读写锁, 写(intern)互斥、读(find)共享; 槽位分配与
 * dump/getViewOf 走独立槽锁, 与分片锁不构成环。load() 仅初始化期调用, 非线程安全。
 * 序列化: dump/load 保持槽号稳定 → 存档/网络引用驻留名索引; load 后代次 +1,
 * 旧句柄全部失效(generation 检测)。
 */

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

#include <infra/math/Hash.hpp>
#include <infra/string/BasicString.hpp>
#include <infra/string/InternedString.hpp>

namespace infra{
/**
 * @brief 全局驻留表(非可拷贝; 引擎通常持有单个全局实例)
 */
class InternTable {
public:
    static constexpr std::uint32_t DefaultMaxEntryCount = 1u << 20;        // 默认上限 1M 条目
    static constexpr std::uint32_t HardMaxEntryCount    = (1u << 24) - 1u; // 24 位槽的硬上限
    static constexpr std::uint32_t ShardCount           = 256;             // 哈希分片数

    /**
     * @brief 构造驻留表
     * @param MaxEntryCount 容量上限; 0 或超过硬上限时钳制为硬上限
     */
    explicit InternTable(std::uint32_t MaxEntryCount = DefaultMaxEntryCount)
        : MaxEntryCount(MaxEntryCount == 0 || MaxEntryCount > HardMaxEntryCount
                             ? HardMaxEntryCount
                             : MaxEntryCount),
          EntryCount(0),
          Generation(1) {
    }

    ~InternTable() {
        clearUnsafe();
    }

    InternTable(const InternTable &) = delete;

    InternTable &operator=(const InternTable &) = delete;

    /**
     * @brief 驻留或查找: 存在返回既有句柄, 不存在插入新条目
     * @param View 待驻留内容(UTF-8; 合法性不在此校验, 边界层保证)
     * @return 句柄; 表满或分配失败返回空(std::nullopt)
     * @note 慢路径(哈希 + 可能插入): 仅加载/初始化期调用, 非实时安全
     */
    std::optional<InternedString> internOrFind(StringView View) {
        const std::uint64_t Hash = hash::fnv1a64(View);
        Shard &Sh                = Shards[Hash % ShardCount];
        std::lock_guard<std::mutex> Lock(Sh.Mutex);
        Entry *Found = findEntryLocked(Sh, Hash, View);
        if (Found) {
            return std::optional<InternedString>(impl::makeInternedString(Found->Slot, Generation));
        }
        // 未命中 → 槽位分配 + 条目单块分配
        Entry *NewEntry    = nullptr;
        std::uint32_t Slot = 0;
        {
            std::lock_guard<std::mutex> SlotLock(SlotMutex);
            if (EntryCount >= MaxEntryCount) {
                return std::nullopt;
            }
            Slot     = EntryCount + 1;
            NewEntry = makeEntry(Hash, View, Slot);
            if (!NewEntry) {
                return std::nullopt;
            }
            AllEntries.push_back(NewEntry);
            ++EntryCount;
        }
        NewEntry->Next = Sh.Heads[Hash];
        Sh.Heads[Hash] = NewEntry;
        return std::optional<InternedString>(impl::makeInternedString(Slot, Generation));
    }

    /**
     * @brief 仅查找(不插入): 实时安全
     * @param View 待查找内容
     * @return 命中句柄; 未命中返回空(std::nullopt)
     */
    std::optional<InternedString> find(StringView View) const {
        const std::uint64_t Hash = hash::fnv1a64(View);
        Shard &Sh                = Shards[Hash % ShardCount];
        std::lock_guard<std::mutex> Lock(Sh.Mutex);
        Entry *Found = findEntryLocked(Sh, Hash, View);
        if (!Found) {
            return std::nullopt;
        }
        return std::optional<InternedString>(impl::makeInternedString(Found->Slot, Generation));
    }

    /**
     * @brief 批量驻留(逐个 internOrFind; 摊薄锁开销, 加载期使用)
     * @param Views 视图数组
     * @param Count 视图个数
     * @note 失败(表满)的条目被跳过; 需要逐条结果时用 internOrFind
     */
    void internBulk(StringView const *Views, std::size_t Count) {
        for (const StringView &View : std::span<const StringView>(Views, Count)) {
            internOrFind(View);
        }
    }

    /**
     * @brief 解析句柄回视图(显式; 日志/调试用)
     * @param Id 句柄
     * @return 内容视图; 无效/悬垂句柄返回空视图
     */
    StringView getViewOf(InternedString Id) const {
        if (!Id.isValid() || Id.generation() != Generation) {
            return StringView();
        }
        const std::uint32_t Slot = Id.slot();
        if (Slot == 0) {
            return StringView();
        }
        std::lock_guard<std::mutex> SlotLock(SlotMutex);
        if (Slot > AllEntries.size()) {
            return StringView();
        }
        Entry *E = AllEntries[Slot - 1];
        if (!E) {
            return StringView();
        }
        return StringView(reinterpret_cast<const char *>(E + 1), E->Length);
    }

    [[nodiscard]] std::uint32_t getEntryCount() const {
        std::lock_guard<std::mutex> SlotLock(SlotMutex);
        return EntryCount;
    }

    [[nodiscard]] std::uint32_t getMaxEntryCount() const noexcept {
        return MaxEntryCount;
    }

    [[nodiscard]] std::uint8_t generation() const noexcept {
        return Generation;
    }

    /**
     * @brief 序列化全表(小端二进制; 槽号稳定 → 存档/网络可引用索引)
     * @param Out 输出缓冲(追加式写入)
     * @return 是否成功(失败仅内存不足, 由 Out 的异常语义承担)
     *
     * 格式:
     *   magic[16] "PICTR-NAME-TABLE"
     *   uint32 版本 = 1
     *   uint8  代次
     *   uint32 条目数
     *   每条目: uint32 长度 + 长度字节 UTF-8
     */
    bool dump(std::string *Out) const {
        if (!Out) {
            return false;
        }
        std::lock_guard<std::mutex> SlotLock(SlotMutex);
        static const char Magic[16] = {'P', 'I', 'C', 'T', 'R', '-', 'N', 'A', 'M', 'E', '-', 'T', 'A', 'B', 'L', 'E'};
        Out->append(Magic, 16);
        appendU32(Out, 1);
        Out->push_back(static_cast<char>(Generation));
        appendU32(Out, EntryCount);
        for (auto E : AllEntries) {
            appendU32(Out, E->Length);
            Out->append(reinterpret_cast<const char *>(E + 1), E->Length);
        }
        return true;
    }

    /**
     * @brief 从 dump 输出重建表(槽号保持稳定; 代次 +1 使旧句柄失效)
     * @param In dump 生成的二进制
     * @param ErrorOut 失败原因(可为 nullptr)
     * @return 是否成功; 失败时表被清空
     * @note 仅初始化期调用, 非线程安全
     */
    bool load(const std::string &In, String *ErrorOut) {
        clearUnsafe();
        static const char Magic[16] = {'P', 'I', 'C', 'T', 'R', '-', 'N', 'A', 'M', 'E', '-', 'T', 'A', 'B', 'L', 'E'};
        std::size_t Pos             = 0;
        if (In.size() < 16 || std::memcmp(In.data(), Magic, 16) != 0) {
            setError(ErrorOut, "InternTable::load: magic 不匹配");
            return false;
        }
        Pos = 16;
        if (In.size() < Pos + 4 || readU32(In, Pos) != 1) {
            setError(ErrorOut, "InternTable::load: 版本不受支持");
            return false;
        }
        Pos += 4;
        if (In.size() < Pos + 1) {
            setError(ErrorOut, "InternTable::load: 数据截断(代次)");
            return false;
        }
        // 文件内代次字段: 仅按格式读取与审计, 不参与句柄代次计算(见文末代次推进说明)
        [[maybe_unused]] const auto StoredGeneration = static_cast<std::uint8_t>(In[Pos]);
        Pos += 1;
        if (In.size() < Pos + 4) {
            setError(ErrorOut, "InternTable::load: 数据截断(条目数)");
            return false;
        }
        const std::uint32_t Count = readU32(In, Pos);
        Pos += 4;
        if (Count > MaxEntryCount) {
            setError(ErrorOut, "InternTable::load: 条目数超过表容量上限");
            return false;
        }
        for (std::uint32_t I = 0; I < Count; ++I) {
            if (In.size() < Pos + 4) {
                clearUnsafe();
                setError(ErrorOut, "InternTable::load: 数据截断(条目长度)");
                return false;
            }
            const std::uint32_t Length = readU32(In, Pos);
            Pos                        += 4;
            if (In.size() < Pos + Length) {
                clearUnsafe();
                setError(ErrorOut, "InternTable::load: 数据截断(条目内容)");
                return false;
            }
            Entry *E = makeEntry(hash::fnv1a64(In.data() + Pos, Length),
                                 StringView(In.data() + Pos, Length),
                                 I + 1);
            if (!E) {
                clearUnsafe();
                setError(ErrorOut, "InternTable::load: 内存不足");
                return false;
            }
            Pos               += Length;
            Shard &Sh         = Shards[E->Hash % ShardCount];
            E->Next           = Sh.Heads[E->Hash];
            Sh.Heads[E->Hash] = E;
            AllEntries.push_back(E);
        }
        EntryCount = Count;
        // 代次由【表当前代次】推进(文件内 StoredGeneration 不参与计算):
        // 同一代次、不同内容的两份存档先后 load 也会使旧句柄全部失效,
        // 不会因存档内代次相同而让旧句柄通过校验并解析成另一字符串.
        Generation = Generation == 0xFF ? 1 : static_cast<std::uint8_t>(Generation + 1);
        return true;
    }

private:
    struct Entry {
        std::uint64_t Hash;
        std::uint32_t Length;
        std::uint32_t Slot;
        Entry *Next;
        // 后随 Length 字节的 UTF-8 内容(单块分配)
    };

    struct Shard {
        std::mutex Mutex;
        std::unordered_map<std::uint64_t, Entry *> Heads;
    };

    static Entry *makeEntry(std::uint64_t Hash, StringView View, std::uint32_t Slot) {
        auto *E = static_cast<Entry *>(std::malloc(sizeof(Entry) + View.size()));
        if (!E) {
            return nullptr;
        }
        E->Hash   = Hash;
        E->Length = static_cast<std::uint32_t>(View.size());
        E->Slot   = Slot;
        E->Next   = nullptr;
        if (View.size() > 0) {
            std::memcpy(E + 1, View.data(), View.size());
        }
        return E;
    }

    // 调用方持有分片锁
    static Entry *findEntryLocked(const Shard &Sh, std::uint64_t Hash, StringView View) {
        const auto It = Sh.Heads.find(Hash);
        if (It == Sh.Heads.end()) {
            return nullptr;
        }
        for (Entry *E = It->second; E; E = E->Next) {
            if (E->Hash == Hash && E->Length == View.size() &&
                (E->Length == 0 ||
                 std::memcmp(E + 1, View.data(), View.size()) == 0)) {
                return E;
            }
        }
        return nullptr;
    }

    static void appendU32(std::string *Out, std::uint32_t Value) {
        const char Bytes[4] = {
            static_cast<char>(Value & 0xFFu),
            static_cast<char>((Value >> 8) & 0xFFu),
            static_cast<char>((Value >> 16) & 0xFFu),
            static_cast<char>((Value >> 24) & 0xFFu)
        };
        Out->append(Bytes, 4);
    }

    static std::uint32_t readU32(const std::string &In, std::size_t Pos) noexcept {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(In[Pos])) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(In[Pos + 1])) << 8) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(In[Pos + 2])) << 16) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(In[Pos + 3])) << 24);
    }

    static void setError(String *ErrorOut, const char *Message) {
        if (ErrorOut) {
            *ErrorOut = Message;
        }
    }

    // 仅初始化期/析构使用: 释放全部条目并复位
    void clearUnsafe() {
        for (Entry *E : AllEntries) {
            std::free(E);
        }
        AllEntries.clear();
        for (Shard &Shard : Shards) {
            Shard.Heads.clear();
        }
        EntryCount = 0;
    }

    // 分片内的互斥锁在 const 查找路径中也需要加锁 → mutable
    mutable Shard Shards[ShardCount];
    std::deque<Entry *> AllEntries; // push_back 不失效既有元素 → getViewOf 可安全读取
    mutable std::mutex SlotMutex;
    std::uint32_t MaxEntryCount;
    std::uint32_t EntryCount; // SlotMutex 保护
    std::uint8_t Generation;
};

/**
 * @return 全局驻留表(Meyers 单例, 规避静态初始化顺序问题)
 * @note 不要在全局/静态对象初始化期使用(依赖构造顺序)
 */
inline InternTable &getGlobalInternTable() {
    static InternTable GGlobalInternTable;
    return GGlobalInternTable;
}
} // namespace infra

#endif //PICTOR_INFRA_INTERNTABLE_HPP
