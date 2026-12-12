//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_BASICSTRING_HPP
#define PICTOR_INFRA_BASICSTRING_HPP

/**
 * @file BasicString.hpp
 * @brief 唯一拥有所有权的字符串模板: 24 字节三态存储(SSO / 独占堆 / COW 共享堆)。
 *
 * 设计不变量(库的合同, 任何实现改动不得破坏):
 *  I1 data()[size()] == CharType(0) 恒成立(空串亦如此);
 *  I2 对象布局与 CowPolicy / SsoPolicy 无关 → 单一 ABI, 策略只是编译期行为差异;
 *  I3 对象内不存自指针(SSO 的 data() 由 this 计算) → 可平凡重定位(memcpy 搬迁);
 *  I4 所有状态下移动构造/赋值与 swap 均 noexcept → 容器扩容走移动;
 *  I5 存储层只见 code unit; 编码合法性是视图/边界层的事;
 *  I6 默认无异常语义: 分配失败走全局失败钩子(默认 abort); try* 系列返回失败;
 *
 * 对象布局(64 位小端, 见 Policies.hpp 的 StringStorage):
 *   判别 = 读对象末字节: 1=SSO / 2=COWHeap / 0=UniqueHeap
 *   (小端: 末字节 = SSO 判别字节 / Capacity 最高字节 / 控制指针最高字节;
 *    COW tag 存放于指针第 56..63 位, 用户空间指针该位恒 0;
 *    大端平台已 #error 拦截, 需退化布局)
 *
 * 堆块(整块 64 对齐, 数据紧跟前缀):
 *   Unique 策略: [size_t Capacity][AllocatorOps] data     (32 字节前缀)
 *   COW    策略: [CowControl 16B][AllocatorOps] data (40 字节前缀, 控制块在偏移 0)
 *   COW 策略下所有堆块都是 COW 块(初始引用计数 1): 拷贝共享、写前分离;
 *   短串(SSO)不参与共享, 引用计数不进入 SSO 路径。
 *
 * 分配器是运行时属性(类型擦除), 存于块前缀, 随值传递; SSO 不携带分配器,
 * 首个触发堆分配的修改使用默认分配器(需要指定分配器时显式 reserve)。
 *
 * SSO 容量: char 21 / char16_t 10 / char32_t 4; DisableSso: 0(仅空串内联)。
 * 迭代器失效: 任何非 const 操作(除 operator[]/at 外)都可能使全部失效。
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <infra/string/impl/storage/Allocator.hpp>
#include <infra/string/impl/storage/Policies.hpp>
#include <infra/string/StringView.hpp>
#include <infra/common/Exception.hpp>

// 大端平台不支持末字节判别技巧
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#  error "infra::BasicString: 24 字节三态布局仅支持小端平台(大端需退化布局)"
#endif

namespace infra{
namespace impl{
constexpr std::size_t BlockAlignment = 64; // 整块对齐: COW 控制块指针低 6 位恒 0

// 唯一所有权堆块前缀(32 字节)
struct UniqueBlock {
    std::size_t Capacity;
    AllocatorOps Ops;
};

// COW 堆块前缀(40 字节): 控制块位于偏移 0, 与块同 64 对齐
template<typename RefCountMode>
struct CowBlock {
    CowControl<RefCountMode> Control;
    AllocatorOps Ops;
};

// 三态模式读取: 末字节判别
template<typename CharType, std::size_t SsoCapacity>
inline EStringMode getModeOf(const StringStorage<CharType, SsoCapacity> &Rep) noexcept {
    std::uint8_t Tail = 0;
    std::memcpy(&Tail, reinterpret_cast<const std::uint8_t *>(&Rep) + sizeof(Rep) - 1, 1);
    return static_cast<EStringMode>(Tail);
}

// COW 控制块指针的 tag 存取:
// 小端下字段末字节 = 指针最高字节。用户空间指针高 16 位恒 0(规范化地址),
// 故 tag 存放在第 56..63 位, 读取时掩掉高字节还原指针。
inline std::uintptr_t tagControlPointer(std::uintptr_t Control) noexcept {
    return Control | (static_cast<std::uintptr_t>(EStringMode::COWHeap) << 56);
}

inline std::uintptr_t untagControlPointer(std::uintptr_t Control) noexcept {
    return Control & ~(static_cast<std::uintptr_t>(0xFF) << 56);
}

// 判别位写入: 恒在联合末字节(小端; 大端已 #error 拦截)
template<typename Rep>
inline void setModeByte(Rep &R, std::uint8_t Flag) noexcept {
    std::memcpy(reinterpret_cast<std::uint8_t *>(&R) + sizeof(R) - 1, &Flag, 1);
}
} // namespace impl

/**
 * @brief 拥有所有权的字符串
 * @tparam CharType 字符类型 char(UTF-8) / char16_t(UTF-16) / char32_t(UTF-32)
 * @tparam CowPolicy 拷贝策略: UniqueOwnership(默认) / CopyOnWrite<计数模式>
 * @tparam SsoPolicy 短串策略: EnableSso(默认) / DisableSso(移动后 data() 稳定)
 * @note size() 返回 code unit 数(与 std::string 惯例一致); 码点遍历走 chars()
 */
template<typename CharType, typename CowPolicy = UniqueOwnership, typename SsoPolicy = EnableSso>
class BasicString {
    static_assert(impl::IsSupportedCharType<CharType>,
                  "BasicString: CharType 仅支持 char / char16_t / char32_t");

public:
    using value_type       = CharType;
    using pointer          = CharType *;
    using const_pointer    = const CharType *;
    using reference        = CharType &;
    using const_reference  = const CharType &;
    using iterator         = CharType *;
    using const_iterator   = const CharType *;
    using size_type        = std::size_t;
    using difference_type  = std::ptrdiff_t;
    using view_type        = BasicStringView<CharType>;
    using code_point_range = CodePointRange<CharType>;

private:
    static constexpr bool IsCow               = impl::IsCowPolicy<CowPolicy>;
    using RefCountMode = typename impl::RefCountModeOf<CowPolicy>::type;
    using CowControl   = impl::CowControl<RefCountMode>;
    using CowBlock     = impl::CowBlock<RefCountMode>;

    static constexpr bool EnableSSO          = impl::IsSsoEnabled<SsoPolicy>;
    static constexpr std::size_t SSOCapacity = impl::SsoCapacityOf<CharType, EnableSSO>::Value;
    using StorageType = impl::StringStorage<CharType, SSOCapacity>;

    // ------------------------------------------------------------------ 布局契约
    static_assert(sizeof(StorageType) == 24, "BasicString: 对象必须是 24 字节三态布局");
    static_assert(std::is_trivially_copyable_v<StorageType>,
                  "BasicString: 布局必须平凡可复制(swap/搬迁依赖字节交换)");
    static_assert(offsetof(StorageType, Sso) == 0 && offsetof(StorageType, Unique) == 0 && offsetof(StorageType, Cow) ==
                  0,
                  "BasicString: 联合成员偏移必须一致");
    static_assert(offsetof(typename StorageType::UniqueRep, Data) == offsetof(typename StorageType::CowRep, Data) &&
                  offsetof(typename StorageType::UniqueRep, Size) == offsetof(typename StorageType::CowRep, Size),
                  "BasicString: 堆模式公共前段(Data/Size)偏移必须一致");
    static_assert(sizeof(impl::UniqueBlock) == 32, "BasicString: 唯一块前缀必须 32 字节");
    static_assert(sizeof(CowBlock) == 40, "BasicString: COW 块前缀必须 40 字节");
    static_assert(sizeof(CowControl) == 16, "BasicString: COW 控制块必须 16 字节");
    // 末字节判别: 判别位恒在对象末字节(字节 23);
    // Unique.Capacity 最高字节 / Cow.Control 最低字节必须位于对象末字节,
    // SSO 内容区 + 长度字节必须止于末字节之前(char32_t 下 SSO 结构不足 24 字节,
    // 判别位独立于 SSO 结构布局, 见 Policies.hpp 的 StringStorage)
    static_assert((SSOCapacity + 1) * sizeof(CharType) + 1 <= sizeof(StorageType) - 1,
                  "BasicString: SSO 内容区必须止于判别字节之前");
    static_assert(offsetof(typename StorageType::UniqueRep, Capacity) + sizeof(std::size_t) - 1 == sizeof(StorageType) - 1,
                  "BasicString: 容量字段最高字节必须位于对象末字节");
    static_assert(offsetof(typename StorageType::CowRep, Control) + sizeof(std::uintptr_t) - 1 ==
                  sizeof(StorageType) - 1,
                  "BasicString: 控制指针最低字节必须位于对象末字节");

    StorageType InnerStorage;

    // ------------------------------------------------------------------ 模式与访问
    [[nodiscard]] impl::EStringMode mode() const noexcept {
        return impl::getModeOf(InnerStorage);
    }

    const CharType *getDataPtr() const noexcept {
        return mode() == impl::EStringMode::SSO ? InnerStorage.Sso.Buffer : InnerStorage.Unique.Data;
    }

    CharType *getMutableDataPtr() noexcept {
        return mode() == impl::EStringMode::SSO ? InnerStorage.Sso.Buffer : InnerStorage.Unique.Data;
    }

    [[nodiscard]] size_type getSizeOf() const noexcept {
        return mode() == impl::EStringMode::SSO
                   ? static_cast<size_type>(InnerStorage.Sso.Length)
                   : InnerStorage.Unique.Size;
    }

    void setSize(size_type NewSize) noexcept {
        if (mode() == impl::EStringMode::SSO) {
            InnerStorage.Sso.Length = static_cast<std::uint8_t>(NewSize);
        }
        else {
            InnerStorage.Unique.Size = NewSize;
        }
    }

    [[nodiscard]] size_type getCapacity() const noexcept {
        if constexpr (IsCow) {
            const impl::EStringMode M = mode();
            if (M == impl::EStringMode::SSO) {
                return SSOCapacity;
            }
            if (M == impl::EStringMode::UniqueHeap) {
                return InnerStorage.Unique.Capacity; // 防御分支: COW 策略常规下不出现
            }
            return getCowControlPtr()->Capacity;
        }
        else {
            return mode() == impl::EStringMode::SSO ? SSOCapacity : InnerStorage.Unique.Capacity;
        }
    }

    static impl::UniqueBlock *getUniquePrefixOf(CharType *Data) noexcept {
        return reinterpret_cast<impl::UniqueBlock *>(reinterpret_cast<std::uint8_t *>(Data) -
                                                              sizeof(impl::UniqueBlock));
    }

    static impl::UniqueBlock *getUniquePrefixOf(const CharType *Data) noexcept {
        return getUniquePrefixOf(const_cast<CharType *>(Data));
    }

    static CowBlock *getCowPrefixOf(CharType *Data) noexcept {
        return reinterpret_cast<CowBlock *>(reinterpret_cast<std::uint8_t *>(Data) -
                                            sizeof(CowBlock));
    }

    static CowBlock *getCowPrefixOf(const CharType *Data) noexcept {
        return getCowPrefixOf(const_cast<CharType *>(Data));
    }

    CowControl *getCowControlPtr() const noexcept {
        return reinterpret_cast<CowControl *>(impl::untagControlPointer(InnerStorage.Cow.Control));
    }

    // 堆块类型随策略分派: Unique 策略 = 唯一块; COW 策略 = COW 块(初始计数 1)
    CharType *allocateHeap(size_type InCapacity, const AllocatorOps &Ops, bool IsNoThrow) {
        if (InCapacity > impl::MaxHeapCapacity) {
            if (!IsNoThrow) {
                reportAllocFailure();
            }
            return nullptr;
        }
        if constexpr (IsCow) {
            const std::size_t Bytes = sizeof(CowBlock) + (InCapacity + 1) * sizeof(CharType);
            void *Raw               = Ops.Allocate(Ops.Self, Bytes, impl::BlockAlignment);
            if (!Raw) {
                if (!IsNoThrow) {
                    reportAllocFailure();
                }
                return nullptr;
            }
            auto *Prefix = static_cast<CowBlock *>(Raw);
            std::construct_at(&Prefix->Control, InCapacity);
            Prefix->Ops = Ops;
            return reinterpret_cast<CharType *>(Prefix + 1);
        }
        else {
            const std::size_t Bytes = sizeof(impl::UniqueBlock) + (InCapacity + 1) * sizeof(CharType);
            void *Raw               = Ops.Allocate(Ops.Self, Bytes, impl::BlockAlignment);
            if (!Raw) {
                if (!IsNoThrow) {
                    reportAllocFailure();
                }
                return nullptr;
            }
            auto *Prefix = static_cast<impl::UniqueBlock *>(Raw);
            Prefix->Capacity = InCapacity;
            Prefix->Ops      = Ops;
            return reinterpret_cast<CharType *>(Prefix + 1);
        }
    }

    // 按唯一块表示回收(与策略无关; COW 策略的防御分支也显式走本路径)
    void deallocateUniqueRep(CharType *Data) noexcept {
        impl::UniqueBlock *Prefix = getUniquePrefixOf(Data);
        const std::size_t Bytes            =
            sizeof(impl::UniqueBlock) + (Prefix->Capacity + 1) * sizeof(CharType);
        const AllocatorOps Ops = Prefix->Ops;
        Ops.Deallocate(Ops.Self, Prefix, Bytes, impl::BlockAlignment);
    }

    void deallocateHeap(CharType *Data) noexcept {
        if constexpr (IsCow) {
            CowBlock *Prefix        = getCowPrefixOf(Data);
            const std::size_t Bytes = sizeof(CowBlock) + (Prefix->Control.Capacity + 1) * sizeof(CharType);
            const AllocatorOps Ops  = Prefix->Ops;
            std::destroy_at(&Prefix->Control);
            Ops.Deallocate(Ops.Self, Prefix, Bytes, impl::BlockAlignment);
        }
        else {
            deallocateUniqueRep(Data);
        }
    }

    // 当前堆块的分配器(调用方保证处于堆模式)
    [[nodiscard]] AllocatorOps getHeapOpsOf() const noexcept {
        if constexpr (IsCow) {
            return getCowPrefixOf(InnerStorage.Cow.Data)->Ops;
        }
        else {
            return getUniquePrefixOf(InnerStorage.Unique.Data)->Ops;
        }
    }

    // 以堆模式安装新块(随策略选择 Unique/Cow 表示)
    void installHeapRep(CharType *InData, size_type InSize, size_type InCapacity) noexcept {
        StorageType NewRep;
        if constexpr (IsCow) {
            (void) InCapacity; // COW 表示不存容量, 容量随控制块
            NewRep.Cow.Data    = InData;
            NewRep.Cow.Size    = InSize;
            NewRep.Cow.Control = impl::tagControlPointer(
                reinterpret_cast<std::uintptr_t>(&getCowPrefixOf(InData)->Control));
        }
        else {
            NewRep.Unique.Data     = InData;
            NewRep.Unique.Size     = InSize;
            NewRep.Unique.Capacity = InCapacity;
        }
        std::memcpy(&InnerStorage, &NewRep, sizeof(InnerStorage));
    }

    void initEmpty() noexcept {
        InnerStorage.Sso.Buffer[0] = CharType(0);
        InnerStorage.Sso.Length    = 0;
        impl::setModeByte(InnerStorage, 1);
    }

    /** @return 释放后引用是否归零(归零则回收块); 仅 COW 策略实例化 */
    bool releaseCowRef() noexcept {
        CowBlock *Prefix = getCowPrefixOf(InnerStorage.Cow.Data);
        if (impl::isCowRelease(&Prefix->Control)) {
            deallocateHeap(InnerStorage.Cow.Data);
            return true;
        }
        return false;
    }

    void destroy() noexcept {
        if constexpr (IsCow) {
            const impl::EStringMode M = mode();
            if (M == impl::EStringMode::COWHeap) {
                releaseCowRef();
            }
            else if (M == impl::EStringMode::UniqueHeap) {
                deallocateUniqueRep(InnerStorage.Unique.Data); // 防御分支: 恒按唯一块表示回收
            }
        }
        else {
            if (mode() != impl::EStringMode::SSO) {
                deallocateHeap(InnerStorage.Unique.Data);
            }
        }
    }

    // ------------------------------------------------------------------ 拷贝
    void copyFrom(const BasicString &Other) {
        if constexpr (IsCow) {
            if (Other.mode() == impl::EStringMode::COWHeap) {
                impl::doCowAcquire(Other.getCowControlPtr());
                std::memcpy(&InnerStorage, &Other.InnerStorage, sizeof(InnerStorage));
                return;
            }
            // COW 策略下其余堆模式不出现(所有堆块都是 COW 块); SSO 直接字节拷贝
            std::memcpy(&InnerStorage, &Other.InnerStorage, sizeof(InnerStorage));
        }
        else {
            if (Other.mode() == impl::EStringMode::SSO) {
                std::memcpy(&InnerStorage, &Other.InnerStorage, sizeof(InnerStorage));
                return;
            }
            const size_type OtherSize     = Other.getSizeOf();
            const size_type OtherCapacity = Other.InnerStorage.Unique.Capacity;
            CharType *NewData             = allocateHeap(OtherCapacity, Other.getHeapOpsOf(), false);
            std::char_traits<CharType>::copy(NewData, Other.InnerStorage.Unique.Data, OtherSize);
            NewData[OtherSize] = CharType(0);
            installHeapRep(NewData, OtherSize, OtherCapacity);
        }
    }

    // ------------------------------------------------------------------ COW detach
    bool detachImpl(bool IsNoThrow) {
        if constexpr (!IsCow) {
            (void) IsNoThrow;
            return true;
        }
        else {
            if (mode() != impl::EStringMode::COWHeap) {
                return true;
            }
            CowControl *Control = getCowControlPtr();
            if (impl::getCowRefCountOf(Control) == 1) {
                return true; // 已独占, 无需动作
            }
            const size_type CurrentSize = InnerStorage.Cow.Size;
            // 短内容回落 SSO(仅启用 SSO 时)
            if (EnableSSO && CurrentSize <= SSOCapacity) {
                StorageType NewRep;
                std::char_traits<CharType>::copy(NewRep.Sso.Buffer, InnerStorage.Cow.Data, CurrentSize);
                NewRep.Sso.Buffer[CurrentSize] = CharType(0);
                NewRep.Sso.Length              = static_cast<std::uint8_t>(CurrentSize);
                impl::setModeByte(NewRep, 1);
                releaseCowRef();
                std::memcpy(&InnerStorage, &NewRep, sizeof(InnerStorage));
                return true;
            }
            // 堆拷贝分离: 新 COW 块(计数 1), 沿用源块分配器.
            // 容量必须在 releaseCowRef 之前保存: 释放引用后控制块可能被并发
            // 销毁(另一线程同时分离), 事后解引用 Control 即 use-after-free.
            const size_type OldCapacity = Control->Capacity;
            CharType *NewData = allocateHeap(OldCapacity, getHeapOpsOf(), IsNoThrow);
            if (!NewData) {
                return false;
            }
            std::char_traits<CharType>::copy(NewData, InnerStorage.Cow.Data, CurrentSize);
            NewData[CurrentSize] = CharType(0);
            releaseCowRef();
            installHeapRep(NewData, CurrentSize, OldCapacity);
            return true;
        }
    }

    // ------------------------------------------------------------------ 增长
    static size_type grownCap(size_type OldCap, size_type Needed) noexcept {
        size_type NewCap = OldCap == 0 ? (SSOCapacity + 1) : OldCap;
        while (NewCap < Needed) {
            if (NewCap > impl::MaxHeapCapacity - NewCap / 2) {
                NewCap = Needed;
                break;
            }
            // DisableSso 下初始容量为 1, NewCap/2 == 0 会停滞 → 步长至少为 1
            const size_type Growth = std::max(NewCap / 2, size_type(1));
            NewCap                 += Growth;
        }
        return NewCap > impl::MaxHeapCapacity ? Needed : NewCap;
    }

    // 前置: 已 detach, 且 Needed > capacity()
    CharType *growTo(size_type Needed, const AllocatorOps &Ops, bool IsNoThrow) {
        const size_type NewCap = grownCap(getCapacity(), Needed);
        CharType *NewData      = allocateHeap(NewCap, Ops, IsNoThrow);
        if (!NewData) {
            return nullptr;
        }
        const size_type CurrentSize = getSizeOf();
        std::char_traits<CharType>::copy(NewData, getDataPtr(), CurrentSize);
        NewData[CurrentSize] = CharType(0);
        if (mode() != impl::EStringMode::SSO) {
            deallocateHeap(getMutableDataPtr());
        }
        installHeapRep(NewData, CurrentSize, NewCap);
        return NewData;
    }

    bool reserveImpl(size_type NewCap, const AllocatorOps &Ops, bool IsNoThrow) {
        if (!detachImpl(IsNoThrow)) {
            return false;
        }
        if (NewCap > impl::MaxHeapCapacity) {
            if (!IsNoThrow) {
                reportAllocFailure();
            }
            return false;
        }
        if (NewCap <= getCapacity()) {
            return true;
        }
        return growTo(NewCap, Ops, IsNoThrow) != nullptr;
    }

    // 长度加法防回绕: OldSize + Added 必须落在 maxSize() 内, 否则按分配失败
    // 路径处理 —— 绝不带着回绕后的小值继续写入(容量检查会被骗过).
    [[nodiscard]] static size_type checkedNewSize(size_type OldSize, size_type Added) {
        if (Added > impl::MaxHeapCapacity - OldSize) {
            reportAllocFailure(); // 现有失败语义: 默认打印并终止
            throwLengthErrorException("BasicString: 请求长度超过 maxSize()"); // 钩子返回后的兜底
        }
        return OldSize + Added;
    }

    CharType *ensureWritableCapacity(size_type Needed) {
        detach();
        if (Needed > getCapacity()) {
            const AllocatorOps Ops = mode() == impl::EStringMode::SSO
                                         ? defaultAllocatorOps()
                                         : getHeapOpsOf();
            if (!growTo(Needed, Ops, false)) {
                // growTo → allocateHeap 已调用 reportAllocFailure(默认终止);
                // 自定义钩子返回后以异常终止该次写入, 绝不返回旧缓冲.
                throwBadAllocException();
            }
        }
        return getMutableDataPtr();
    }

    // ------------------------------------------------------------------ 视图辅助
    bool overlapsSelf(const CharType *Data, size_type Count) const noexcept {
        return Count > 0 && Data >= getDataPtr() && Data < getDataPtr() + getSizeOf();
    }

public:
    // ================================================================== 构造/析构
    /** @brief 空串: SSO 空态, 零分配 */
    BasicString() noexcept {
        initEmpty();
    }

    /** @brief 拷贝构造: 唯一策略深拷贝; COW 策略共享堆块(短串直接拷贝) */
    BasicString(const BasicString &Other) {
        copyFrom(Other);
    }

    /** @brief 移动构造: 全状态 noexcept(SSO 拷贝 24 字节 / 堆指针窃取 / COW 指针转移) */
    BasicString(BasicString &&Other) noexcept {
        std::memcpy(&InnerStorage, &Other.InnerStorage, sizeof(InnerStorage));
        Other.initEmpty();
    }

    /**
     * @brief 从 NUL 结尾字符串构造
     * @param Str nullptr 视为空串
     */
    BasicString(const CharType *Str) {
        initEmpty();
        append(Str);
    }

    /**
     * @brief 从显式长度序列构造(内容可含 '\0')
     * @param Data 序列起始; nullptr 且 Count>0 视为空
     * @param Count 单元数
     */
    BasicString(const CharType *Data, size_type Count) {
        initEmpty();
        append(Data, Count);
    }

    /** @brief 从视图构造 */
    BasicString(view_type View) {
        initEmpty();
        append(View.data(), View.size());
    }

    /**
     * @brief 指定分配器构造
     * @param Ops 分配器; 内容超过 SSO 容量时使用并随值保留
     * @param View 初始内容
     * @note 内容落在 SSO 内时分配器不保留(SSO 不触碰分配器),
     *       后续首次堆增长使用默认分配器; 需要严格绑定分配器时用 reserve 显式预留
     */
    BasicString(const AllocatorOps &Ops, view_type View) {
        initEmpty();
        reserve(View.size(), Ops);
        append(View.data(), View.size());
    }

    /** @brief 从标准库 string_view 构造 */
    BasicString(std::basic_string_view<CharType> View) : BasicString(view_type(View)) {
    }

    ~BasicString() {
        destroy();
    }

    // ================================================================== 赋值
    /** @brief 拷贝赋值(强异常安全: 先拷贝临时再交换) */
    BasicString &operator=(const BasicString &Other) {
        if (this != &Other) {
            BasicString Tmp(Other);
            swap(Tmp);
        }
        return *this;
    }

    /** @brief 移动赋值: 全状态 noexcept */
    BasicString &operator=(BasicString &&Other) noexcept {
        if (this != &Other) {
            destroy();
            std::memcpy(&InnerStorage, &Other.InnerStorage, sizeof(InnerStorage));
            Other.initEmpty();
        }
        return *this;
    }

    BasicString &operator=(view_type View) {
        BasicString Tmp(View);
        swap(Tmp);
        return *this;
    }

    BasicString &operator=(const CharType *Str) {
        BasicString Tmp(Str);
        swap(Tmp);
        return *this;
    }

    BasicString &operator=(std::basic_string_view<CharType> View) {
        return operator=(view_type(View));
    }

    // ================================================================== 容量
    /** @return code unit 数(与 std::string 惯例一致; 内容可含 '\0') */
    [[nodiscard]] size_type size() const noexcept {
        return getSizeOf();
    }

    [[nodiscard]] bool isEmpty() const noexcept {
        return getSizeOf() == 0;
    }

    /** @return 当前容量; SSO 时报告 SSO 上限 */
    [[nodiscard]] size_type capacity() const noexcept {
        return getCapacity();
    }

    static constexpr size_type maxSize() noexcept {
        return static_cast<size_type>(impl::MaxHeapCapacity);
    }

    static constexpr size_type ssoCapacity() noexcept {
        return static_cast<size_type>(SSOCapacity);
    }

    /**
     * @brief 预留容量(默认分配器)
     * @param NewCap 目标容量; 超过 maxSize() 时触发分配失败钩子
     */
    void reserve(size_type NewCap) {
        reserveImpl(NewCap, defaultAllocatorOps(), false);
    }

    /**
     * @brief 预留容量(指定分配器, 块将携带该分配器并随值传递)
     * @param NewCap 目标容量
     * @param Ops 分配器
     */
    void reserve(size_type NewCap, const AllocatorOps &Ops) {
        reserveImpl(NewCap, Ops, false);
    }

    /**
     * @brief 预留容量(不抛/不 abort 版本)
     * @param NewCap 目标容量
     * @return 是否成功; 失败时对象保持原状
     */
    bool tryReserve(size_type NewCap) noexcept {
        return reserveImpl(NewCap, defaultAllocatorOps(), true);
    }

    /** @brief 收缩容量到恰好容纳内容; 短内容回落 SSO */
    void shrinkToFit() {
        detach();
        if (mode() == impl::EStringMode::SSO) {
            return;
        }
        const size_type CurrentSize = getSizeOf();
        if (EnableSSO && CurrentSize <= SSOCapacity) {
            StorageType NewRep;
            std::char_traits<CharType>::copy(NewRep.Sso.Buffer, getMutableDataPtr(), CurrentSize);
            NewRep.Sso.Buffer[CurrentSize] = CharType(0);
            NewRep.Sso.Length        = static_cast<std::uint8_t>(CurrentSize);
            impl::setModeByte(NewRep, 1);
            deallocateHeap(getMutableDataPtr());
            std::memcpy(&InnerStorage, &NewRep, sizeof(InnerStorage));
            return;
        }
        if (getCapacity() == CurrentSize) {
            return;
        }
        CharType *NewData = allocateHeap(CurrentSize, getHeapOpsOf(), false);
        std::char_traits<CharType>::copy(NewData, getMutableDataPtr(), CurrentSize);
        NewData[CurrentSize] = CharType(0);
        deallocateHeap(getMutableDataPtr());
        installHeapRep(NewData, CurrentSize, CurrentSize);
    }

    /** @brief 清空内容(释放堆块/COW 引用), 回到空 SSO */
    void clear() noexcept {
        destroy();
        initEmpty();
    }

    // ================================================================== 元素访问
    /**
     * @brief 单元访问(code unit 语义; 非 const 版本对 COW 串先 detach)
     * @param Index 单元下标; 越界为未定义行为
     */
    CharType &operator[](size_type Index) {
        detach();
        return getMutableDataPtr()[Index];
    }

    const CharType &operator[](size_type Index) const noexcept {
        return getDataPtr()[Index];
    }

    /**
     * @brief 边界检查的单元访问
     * @param Index 单元下标; 越界抛 std::out_of_range
     */
    CharType &at(size_type Index) {
        if (Index >= getSizeOf()) {
            throwOutOfRangeException("BasicString::at: 下标越界");
        }
        return (*this)[Index];
    }

    const CharType &at(size_type Index) const {
        if (Index >= getSizeOf()) {
            throwOutOfRangeException("BasicString::at: 下标越界");
        }
        return getDataPtr()[Index];
    }

    /**
     * @brief 可写数据指针
     * @note 恒空终止; 非 const 访问对 COW 串触发分离; 修改 [size()] 以外的内容破坏不变量 I1
     */
    CharType *data() {
        detach();
        return getMutableDataPtr();
    }

    /** @return 只读数据指针(恒空终止) */
    const CharType *data() const noexcept {
        return getDataPtr();
    }

    /** @return 只读数据指针(恒空终止) */
    const CharType *asCStr() const noexcept {
        return getDataPtr();
    }

    CharType &front() {
        detach();
        return getMutableDataPtr()[0];
    }

    const CharType &front() const noexcept {
        return getDataPtr()[0];
    }

    CharType &back() {
        detach();
        return getMutableDataPtr()[getSizeOf() - 1];
    }

    const CharType &back() const noexcept {
        return getDataPtr()[getSizeOf() - 1];
    }

    /** @return 首码点; 空串为未定义行为 */
    [[nodiscard]] char32_t getFrontCodePoint() const noexcept {
        return unicode::Decoder<CharType>::decode(getDataPtr(), nullptr);
    }

    /** @return 末码点; 空串为未定义行为 */
    [[nodiscard]] char32_t getBackCodePoint() const noexcept {
        const CharType *P = unicode::Advance<CharType>::prev(getDataPtr(), getDataPtr() + getSizeOf());
        return unicode::Decoder<CharType>::decode(P, nullptr);
    }

    // ================================================================== 视图
    /** @brief 隐式退化为非拥有视图(比较矩阵的统一入口) */
    [[nodiscard]] operator view_type() const noexcept {
        return view_type(getDataPtr(), getSizeOf());
    }

    [[nodiscard]] view_type view() const noexcept {
        return view_type(getDataPtr(), getSizeOf());
    }

    /** @brief 码点范围(解码代价显式化: 分类见 CodePointIterator.hpp) */
    [[nodiscard]] code_point_range chars() const noexcept {
        return code_point_range(getDataPtr(), getDataPtr() + getSizeOf());
    }

    /**
     * @brief 非拥有子视图
     * @param Pos 起始单元偏移; 越界抛 std::out_of_range
     * @param Count 单元数; NPos 表示到末尾
     */
    [[nodiscard]] view_type subview(size_type Pos, size_type Count = view_type::NPos) const {
        return view().subview(Pos, Count);
    }

    /**
     * @brief 拥有子串(显式命名: 分配可见)
     * @param Pos 起始单元偏移; 越界抛 std::out_of_range
     * @param Count 单元数; NPos 表示到末尾
     */
    BasicString substr(size_type Pos, size_type Count = view_type::NPos) const {
        if (Pos > getSizeOf()) {
            throwOutOfRangeException("BasicString::substr: 起始位置越界");
        }
        return BasicString(view_type(getDataPtr() + Pos,
                                     Count < getSizeOf() - Pos ? Count : getSizeOf() - Pos));
    }

    // ================================================================== 修改
    /**
     * @brief 追加序列(内容可含 '\0'; 支持自追加)
     * @param Data 序列起始
     * @param Count 单元数
     */
    BasicString &append(const CharType *Data, size_type Count) {
        if (Count == 0 || !Data) {
            return *this;
        }
        // 自引用防护: 先拷贝到临时再追加
        if (overlapsSelf(Data, Count)) {
            BasicString Tmp(Data, Count);
            return append(Tmp.data(), Tmp.size());
        }
        const size_type OldSize = getSizeOf();
        const size_type NewSize = checkedNewSize(OldSize, Count);
        CharType *P             = ensureWritableCapacity(NewSize);
        std::char_traits<CharType>::copy(P + OldSize, Data, Count);
        setSize(NewSize);
        P[NewSize] = CharType(0);
        return *this;
    }

    BasicString &append(view_type View) {
        return append(View.data(), View.size());
    }

    /** @brief 追加 NUL 结尾字符串 */
    BasicString &append(const CharType *Str) {
        if (!Str) {
            return *this;
        }
        return append(Str, view_type(Str).size());
    }

    /** @brief 追加单个单元 */
    BasicString &append(CharType C) {
        return append(&C, 1);
    }

    /** @brief 追加 Count 个相同单元 */
    BasicString &append(size_type Count, CharType C) {
        if (Count == 0) {
            return *this;
        }
        const size_type OldSize = getSizeOf();
        const size_type NewSize = checkedNewSize(OldSize, Count);
        CharType *P             = ensureWritableCapacity(NewSize);
        std::char_traits<CharType>::assign(P + OldSize, Count, C);
        setSize(NewSize);
        P[NewSize] = CharType(0);
        return *this;
    }

    /** @brief 零片段追加(空操作, 为模板一致性) */
    BasicString &appendAll() {
        return *this;
    }

    /**
     * @brief 一次计算总长、一次分配、顺序写入(避免链式 + 的中间临时)
     * @param First 首个片段
     * @param ViewList 其余片段; 全部可隐式转为 view_type(视图/字符串/字面量)
     * @note 片段可来自本串: 自引用时先把全部片段从【当前仍有效】的源缓冲
     *       拷入新块再一次性安装, 绝不逐项追加(逐项在扩容后引用已释放的旧块).
     */
    template<typename... Views>
    BasicString &appendAll(view_type First, Views &&... ViewList) {
        const view_type Arr[] = {First, view_type(static_cast<Views &&>(ViewList))...};
        // ① 累计总长(逐段防回绕)
        size_type Total = 0;
        for (const view_type &V : Arr) {
            if (V.size() > impl::MaxHeapCapacity - Total) {
                reportAllocFailure(); // 现有失败语义: 默认打印并终止
                throwLengthErrorException("BasicString::appendAll: 片段总长超过 maxSize()");
            }
            Total += V.size();
        }
        const size_type OldSize = getSizeOf();
        const size_type NewSize = checkedNewSize(OldSize, Total);
        if (Total == 0) {
            return *this;
        }
        // ② 自引用判定
        bool SelfAlias = false;
        for (const view_type &V : Arr) {
            if (overlapsSelf(V.data(), V.size())) {
                SelfAlias = true;
                break;
            }
        }
        if (SelfAlias) {
            // 先全量拷贝再安装: 源缓冲(堆或 SSO)在安装前保持有效, 拷贝期间
            // 绝不被修改; 旧 rep 最后由 destroy() 按所有权语义释放(COW 共享仅减引用).
            const AllocatorOps Ops = mode() == impl::EStringMode::SSO
                                         ? defaultAllocatorOps()
                                         : getHeapOpsOf();
            CharType *NewData = allocateHeap(NewSize, Ops, false);
            if (!NewData) {
                throwBadAllocException(); // allocateHeap 已走 reportAllocFailure; 钩子返回后兜底
            }
            std::char_traits<CharType>::copy(NewData, getDataPtr(), OldSize); // 原有内容
            size_type Offset = OldSize;
            for (const view_type &V : Arr) {
                std::char_traits<CharType>::copy(NewData + Offset, V.data(), V.size());
                Offset += V.size();
            }
            NewData[Offset] = CharType(0);
            destroy();
            installHeapRep(NewData, Offset, NewSize);
            return *this;
        }
        // ③ 常规路径: 一次性扩容 + 顺序写入
        CharType *P      = ensureWritableCapacity(NewSize);
        size_type Offset = OldSize;
        for (const view_type &V : Arr) {
            std::char_traits<CharType>::copy(P + Offset, V.data(), V.size());
            Offset += V.size();
        }
        setSize(Offset);
        P[Offset] = CharType(0);
        return *this;
    }

    void pushBack(CharType C) {
        append(C);
    }

    /** @brief 移除末单元; 空串为未定义行为 */
    void popBack() {
        detach();
        const size_type CurrentSize = getSizeOf();
        setSize(CurrentSize - 1);
        getMutableDataPtr()[CurrentSize - 1] = CharType(0);
    }

    /**
     * @brief 在指定位置插入序列
     * @param Pos 插入位置(单元偏移); 越界抛 std::out_of_range
     * @param View 插入内容
     */
    BasicString &insert(size_type Pos, view_type View) {
        if (Pos > getSizeOf()) {
            throwOutOfRangeException("BasicString::insert: 位置越界");
        }
        if (overlapsSelf(View.data(), View.size())) {
            BasicString Tmp(View);
            return insert(Pos, Tmp.view());
        }
        const size_type OldSize = getSizeOf();
        const size_type NewSize = checkedNewSize(OldSize, View.size());
        CharType *P             = ensureWritableCapacity(NewSize);
        std::char_traits<CharType>::move(P + Pos + View.size(), P + Pos, OldSize - Pos);
        std::char_traits<CharType>::copy(P + Pos, View.data(), View.size());
        setSize(NewSize);
        P[NewSize] = CharType(0);
        return *this;
    }

    /** @brief 在指定位置插入 Count 个相同单元 */
    BasicString &insert(size_type Pos, size_type Count, CharType C) {
        if (Pos > getSizeOf()) {
            throwOutOfRangeException("BasicString::insert: 位置越界");
        }
        const size_type OldSize = getSizeOf();
        const size_type NewSize = checkedNewSize(OldSize, Count);
        CharType *P             = ensureWritableCapacity(NewSize);
        std::char_traits<CharType>::move(P + Pos + Count, P + Pos, OldSize - Pos);
        std::char_traits<CharType>::assign(P + Pos, Count, C);
        setSize(NewSize);
        P[NewSize] = CharType(0);
        return *this;
    }

    /**
     * @brief 删除 [Pos, Pos+Count) 的单元
     * @param Pos 起始偏移; 越界抛 std::out_of_range
     * @param Count 单元数; NPos 表示到末尾
     */
    BasicString &erase(size_type Pos = 0, size_type Count = view_type::NPos) {
        if (Pos > getSizeOf()) {
            throwOutOfRangeException("BasicString::erase: 位置越界");
        }
        const size_type EraseCount = Count < getSizeOf() - Pos ? Count : getSizeOf() - Pos;
        if (EraseCount == 0) {
            return *this;
        }
        detach();
        const size_type CurrentSize = getSizeOf();
        CharType *P                 = getMutableDataPtr();
        std::char_traits<CharType>::move(P + Pos, P + Pos + EraseCount, CurrentSize - Pos - EraseCount + 1);
        setSize(CurrentSize - EraseCount);
        return *this;
    }

    /**
     * @brief 替换 [Pos, Pos+Count) 为 View
     * @param Pos 起始偏移; 越界抛 std::out_of_range
     * @param Count 被替换单元数; NPos 表示到末尾
     * @param View 替换内容(可来自本串, 内部已防护)
     */
    BasicString &replace(size_type Pos, size_type Count, view_type View) {
        if (Pos > getSizeOf()) {
            throwOutOfRangeException("BasicString::replace: 位置越界");
        }
        const size_type ReplaceCount = Count < getSizeOf() - Pos ? Count : getSizeOf() - Pos;
        if (overlapsSelf(View.data(), View.size())) {
            BasicString Tmp(View);
            return replace(Pos, ReplaceCount, Tmp.view());
        }
        const size_type OldSize = getSizeOf();
        const size_type NewSize = checkedNewSize(OldSize - ReplaceCount, View.size());
        CharType *P             = ensureWritableCapacity(NewSize);
        if (View.size() != ReplaceCount) {
            std::char_traits<CharType>::move(P + Pos + View.size(),
                                             P + Pos + ReplaceCount,
                                             OldSize - Pos - ReplaceCount);
        }
        std::char_traits<CharType>::copy(P + Pos, View.data(), View.size());
        setSize(NewSize);
        P[NewSize] = CharType(0);
        return *this;
    }

    /**
     * @brief 调整长度
     * @param NewSize 目标单元数
     * @param Fill 增长部分的填充单元
     */
    void resize(size_type NewSize, CharType Fill = CharType(0)) {
        const size_type OldSize = getSizeOf();
        if (NewSize <= OldSize) {
            detach();
            setSize(NewSize);
            getMutableDataPtr()[NewSize] = CharType(0);
            return;
        }
        CharType *P = ensureWritableCapacity(NewSize);
        std::char_traits<CharType>::assign(P + OldSize, NewSize - OldSize, Fill);
        setSize(NewSize);
        P[NewSize] = CharType(0);
    }

    BasicString &operator+=(view_type View) {
        return append(View);
    }

    BasicString &operator+=(const CharType *Str) {
        return append(Str);
    }

    BasicString &operator+=(CharType C) {
        return append(C);
    }

    // ================================================================== 查找(转发视图)
    size_type find(view_type Needle, size_type Pos = 0) const noexcept {
        return view().find(Needle, Pos);
    }

    size_type find(CharType C, size_type Pos = 0) const noexcept {
        return view().find(C, Pos);
    }

    size_type rfind(view_type Needle, size_type Pos = view_type::NPos) const noexcept {
        return view().rfind(Needle, Pos);
    }

    size_type rfind(CharType C, size_type Pos = view_type::NPos) const noexcept {
        return view().rfind(C, Pos);
    }

    bool startsWith(view_type Prefix) const noexcept {
        return view().startsWith(Prefix);
    }

    bool endsWith(view_type Suffix) const noexcept {
        return view().endsWith(Suffix);
    }

    bool contains(view_type Needle) const noexcept {
        return view().contains(Needle);
    }

    bool contains(CharType C) const noexcept {
        return view().contains(C);
    }

    // ================================================================== COW
    /**
     * @brief 强制分离共享缓冲(COW 策略): 之后本串独占存储
     * @note 唯一所有权策略下为空操作; 跨线程共享时先 detach 再写是安全用法
     */
    void detach() {
        if (!detachImpl(false)) {
            // detachImpl 内 allocateHeap 已走 reportAllocFailure(默认终止);
            // 自定义钩子返回后以异常兜底, 绝不带着共享缓冲继续写.
            throwBadAllocException();
        }
    }

    /** @return 是否与其他实例共享底层缓冲(仅 COW 策略有意义) */
    [[nodiscard]] bool isCowShared() const noexcept {
        if constexpr (IsCow) {
            return mode() == impl::EStringMode::COWHeap &&
                   impl::getCowRefCountOf(getCowControlPtr()) > 1;
        }
        else {
            return false;
        }
    }

    // ================================================================== 交换
    /** @brief 交换内容: 24 字节交换, 任意模式组合下 noexcept(无自指针, 布局统一) */
    void swap(BasicString &Other) noexcept {
        if (this == &Other) {
            return;
        }
        StorageType Tmp;
        std::memcpy(&Tmp, &InnerStorage, sizeof(InnerStorage));
        std::memcpy(&InnerStorage, &Other.InnerStorage, sizeof(InnerStorage));
        std::memcpy(&Other.InnerStorage, &Tmp, sizeof(InnerStorage));
    }

    // ================================================================== 转换
    /** @brief 物化为标准库字符串(显式, 交互逃生口) */
    std::basic_string<CharType> toStdBasicString() const {
        return std::basic_string<CharType>(getDataPtr(), getSizeOf());
    }

    // ================================================================== 比较
    // 同编码比较走视图(UTF-8 字节序 == 码点序, 无需解码);
    // 跨编码比较用 unicode::codepointsEqual / codepointsCompare。
    friend bool operator==(const BasicString &L, const BasicString &R) noexcept {
        return L.view() == R.view();
    }

    friend bool operator==(const BasicString &L, view_type R) noexcept {
        return L.view() == R;
    }

    friend bool operator==(view_type L, const BasicString &R) noexcept {
        return L == R.view();
    }

    friend bool operator==(const BasicString &L, const CharType *R) noexcept {
        return L.view() == view_type(R);
    }

    friend bool operator==(const CharType *L, const BasicString &R) noexcept {
        return view_type(L) == R.view();
    }

    friend bool operator!=(const BasicString &L, const BasicString &R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(const BasicString &L, view_type R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(view_type L, const BasicString &R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(const BasicString &L, const CharType *R) noexcept {
        return !(L == R);
    }

    friend bool operator!=(const CharType *L, const BasicString &R) noexcept {
        return !(L == R);
    }

    friend bool operator<(const BasicString &L, const BasicString &R) noexcept {
        return L.view() < R.view();
    }

    friend bool operator<(const BasicString &L, view_type R) noexcept {
        return L.view() < R;
    }

    friend bool operator<(view_type L, const BasicString &R) noexcept {
        return L < R.view();
    }

    friend bool operator<(const BasicString &L, const CharType *R) noexcept {
        return L.view() < view_type(R);
    }

    friend bool operator<(const CharType *L, const BasicString &R) noexcept {
        return view_type(L) < R.view();
    }

    friend bool operator<=(const BasicString &L, const BasicString &R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(const BasicString &L, view_type R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(view_type L, const BasicString &R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(const BasicString &L, const CharType *R) noexcept {
        return !(R < L);
    }

    friend bool operator<=(const CharType *L, const BasicString &R) noexcept {
        return !(R < L);
    }

    friend bool operator>(const BasicString &L, const BasicString &R) noexcept {
        return R < L;
    }

    friend bool operator>(const BasicString &L, view_type R) noexcept {
        return R < L;
    }

    friend bool operator>(view_type L, const BasicString &R) noexcept {
        return R < L;
    }

    friend bool operator>(const BasicString &L, const CharType *R) noexcept {
        return R < L;
    }

    friend bool operator>(const CharType *L, const BasicString &R) noexcept {
        return R < L;
    }

    friend bool operator>=(const BasicString &L, const BasicString &R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(const BasicString &L, view_type R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(view_type L, const BasicString &R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(const BasicString &L, const CharType *R) noexcept {
        return !(L < R);
    }

    friend bool operator>=(const CharType *L, const BasicString &R) noexcept {
        return !(L < R);
    }
};

/** @brief 自由交换函数(配合 std::swap / 容器) */
template<typename CharType, typename CowPolicy, typename SsoPolicy>
inline void swap(BasicString<CharType, CowPolicy, SsoPolicy> &L,
                 BasicString<CharType, CowPolicy, SsoPolicy> &R) noexcept {
    L.swap(R);
}

// 常用别名: 引擎主串为 UTF-8(char 存储, 编码语义由视图层承担)
using String   = BasicString<char>;
using String16 = BasicString<char16_t>;
using String32 = BasicString<char32_t>;
} // namespace infra

#endif //PICTOR_INFRA_BASICSTRING_HPP
