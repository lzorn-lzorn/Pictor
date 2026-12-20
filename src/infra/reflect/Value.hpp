#pragma once
// Value.hpp — 类型擦除值: ValueRef(借用视图)与 ValueBox(拥有值, SBO)。
//
// 值在反射层与消费层之间传递的通用载体: 全部内存操作经 TypeOps, 小对象
// 内联(零堆分配), 大对象对齐堆分配; 借用语义带 Anchor 保活, 共享/独占
// 语义带释放函数。move-only 类型的拷贝在调用期硬错误。

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

#include <infra/common/Exception.hpp>
#include <infra/reflect/TypeMeta.hpp>

namespace infra {

/**
 * @brief 借用视图(不拥有存储)
 */
struct ValueRef {
    const TypeMeta *Type = nullptr;
    void *Data           = nullptr;
    bool IsConst         = false;
    EStorageKind Kind    = EStorageKind::Borrow;
    Anchor KeepAlive;                         // Borrow 时保活 owner
};

/**
 * @brief 拥有一个类型擦除值(内联小对象优化)
 */
class ValueBox {
public:
    ValueBox() = default;

    ValueBox(ValueBox &&Other) noexcept {
        moveFromBox(std::move(Other));
    }

    ValueBox(const ValueBox &Other) {
        copyFromBox(Other);
    }

    ValueBox &operator=(ValueBox &&Other) noexcept {
        if (this != &Other) {
            reset();
            moveFromBox(std::move(Other));
        }
        return *this;
    }

    ValueBox &operator=(const ValueBox &Other) {
        if (this != &Other) {
            reset();
            copyFromBox(Other);
        }
        return *this;
    }

    ~ValueBox() {
        reset();
    }

    /**
     * @brief 默认构造一个值
     * @param Meta 类型元对象(不可为 null, 需具备 DefaultConstruct)
     * @return 拥有默认构造值的盒
     */
    [[nodiscard]] static ValueBox defaultConstruct(const TypeMeta *Meta) {
        ValueBox Box;
        if (!Meta || !Meta->Ops.DefaultConstruct) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: type '{}' is not default-constructible",
                                          Meta ? Meta->Id.QualifiedName : "?");
        }
        void *Storage = Box.acquireStorage(*Meta);
        Meta->Ops.DefaultConstruct(Storage);
        Box.Type = Meta;
        Box.IsConstructed = true;
        return Box;
    }

    /**
     * @brief 拷贝构造一个值
     * @param Meta 类型元对象(需具备 CopyConstruct)
     * @param Src 源对象内存
     * @return 拥有拷贝的盒
     */
    [[nodiscard]] static ValueBox copyFrom(const TypeMeta *Meta, const void *Src) {
        ValueBox Box;
        if (!Meta || !Meta->Ops.CopyConstruct) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: type '{}' is not copy-constructible",
                                          Meta ? Meta->Id.QualifiedName : "?");
        }
        void *Storage = Box.acquireStorage(*Meta);
        Meta->Ops.CopyConstruct(Storage, Src);
        Box.Type = Meta;
        Box.IsConstructed = true;
        return Box;
    }

    /**
     * @brief 移动构造一个值(平凡可搬迁时退化为 memcpy)
     * @param Meta 类型元对象(需具备 MoveConstruct 或平凡可搬迁)
     * @param Src 源对象内存(移动后状态未定义, 但必须仍可析构)
     * @return 拥有移动结果的盒
     */
    [[nodiscard]] static ValueBox moveFrom(const TypeMeta *Meta, void *Src) {
        ValueBox Box;
        if (!Meta) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: moveFrom requires a registered type");
        }
        void *Storage = Box.acquireStorage(*Meta);
        if (Meta->Ops.MoveConstruct) {
            Meta->Ops.MoveConstruct(Storage, Src);
        } else if (Meta->Ops.IsTriviallyRelocatable || hasTrait(Meta->Traits, ETraitFlag::TriviallyCopyable)) {
            memcpyTrivial(Storage, Src, Meta->Size);
        } else {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: type '{}' is not movable",
                                          Meta->Id.QualifiedName);
        }
        Box.Type = Meta;
        Box.IsConstructed = true;
        return Box;
    }

    /**
     * @brief 借用(不拥有): 存指针 + 保活锚
     * @param Meta 类型元对象
     * @param Data 借用指针(可为 null, 表示空)
     * @param IsConst 是否只读借用
     * @param KeepAliveAnchor owner 保活锚
     * @return 借用盒
     */
    [[nodiscard]] static ValueBox borrow(const TypeMeta *Meta, void *Data, bool IsConst,
                                         Anchor KeepAliveAnchor = {}) {
        ValueBox Box;
        Box.Type = Meta;
        Box.Kind = EStorageKind::Borrow;
        Box.Payload = Data;
        Box.IsConstFlag = IsConst;
        Box.KeepAlive = std::move(KeepAliveAnchor);
        return Box;
    }

    /**
     * @brief 接管共享/独占载荷(引用计数由载荷自身维护)
     * @param Meta 类型元对象(叶子类型)
     * @param StorageKind Shared/Unique
     * @param PayloadPtr 载荷指针
     * @param ReleaseFn 载荷释放函数
     * @param KeepAliveAnchor 附加保活锚
     * @return 接管盒
     */
    [[nodiscard]] static ValueBox adopt(const TypeMeta *Meta, EStorageKind StorageKind,
                                        void *PayloadPtr, void (*ReleaseFn)(void *),
                                        Anchor KeepAliveAnchor = {}) {
        ValueBox Box;
        Box.Type = Meta;
        Box.Kind = StorageKind;
        Box.Payload = PayloadPtr;
        Box.Release = ReleaseFn;
        Box.KeepAlive = std::move(KeepAliveAnchor);
        return Box;
    }

    /**
     * @brief 平凡拷贝(未注册的标量/枚举载荷; 无析构)
     * @param Src 源内存
     * @param Size 字节数(必须 ≤ 内联容量)
     * @return 平凡盒
     */
    [[nodiscard]] static ValueBox trivialCopy(const void *Src, size_t Size) {
        ValueBox Box;
        memcpyTrivial(Box.InlineStorage, Src, Size);
        Box.IsConstructed = true;
        Box.TrivialSize = Size;
        return Box;
    }

    /**
     * @brief 平凡赋值(标量结果写入)
     * @param Src 源内存
     * @param Size 字节数
     */
    void assignTrivial(const void *Src, size_t Size) {
        reset();
        memcpyTrivial(InlineStorage, Src, Size);
        IsConstructed = true;
        TrivialSize = Size;
    }

    /**
     * @brief 移动赋值(结果槽写入)
     * @param Meta 类型元对象
     * @param Src 源内存
     */
    void assignMove(const TypeMeta *Meta, void *Src) {
        reset();
        *this = moveFrom(Meta, Src);
    }

    /**
     * @brief 借用赋值(结果槽写入)
     */
    void assignBorrow(const TypeMeta *Meta, void *Data, bool IsConst, Anchor KeepAliveAnchor = {}) {
        reset();
        *this = borrow(Meta, Data, IsConst, std::move(KeepAliveAnchor));
    }

    /**
     * @brief 清空并释放所拥有的一切
     */
    void reset() noexcept {
        releaseOwned();
        Type = nullptr;
        Kind = EStorageKind::Value;
        KeepAlive.reset();
        Payload = nullptr;
        Release = nullptr;
        Heap = nullptr;
        IsConstructed = false;
        TrivialSize = 0;
        IsConstFlag = false;
    }

    /**
     * @brief 借用视图(调用期间只读)
     * @return 视图
     */
    [[nodiscard]] ValueRef ref() const {
        ValueRef R;
        R.Type = Type;
        R.Data = const_cast<void *>(raw());
        R.IsConst = IsConstFlag;
        R.Kind = Kind;
        R.KeepAlive = KeepAlive;
        return R;
    }

    /**
     * @brief 载荷指针(Value = 存储; Borrow/Shared/Unique = 载荷)
     */
    [[nodiscard]] void *raw() noexcept {
        if (Kind == EStorageKind::Value) {
            return Heap ? Heap : InlineStorage;
        }
        return Payload;
    }

    [[nodiscard]] const void *raw() const noexcept {
        if (Kind == EStorageKind::Value) {
            return Heap ? Heap : InlineStorage;
        }
        return Payload;
    }

    [[nodiscard]] const TypeMeta *type() const noexcept {
        return Type;
    }

    [[nodiscard]] EStorageKind kind() const noexcept {
        return Kind;
    }

    [[nodiscard]] const Anchor &anchor() const noexcept {
        return KeepAlive;
    }

    /**
     * @brief 是否持有有效载荷
     */
    [[nodiscard]] bool hasValue() const noexcept {
        return IsConstructed || Payload != nullptr;
    }

    /**
     * @brief 是否为空借用(借用 null)
     */
    [[nodiscard]] bool isNull() const noexcept {
        return Kind == EStorageKind::Borrow && Payload == nullptr && Type != nullptr;
    }

private:
    static constexpr size_t InlineBytes = 2 * sizeof(void *);

    void *acquireStorage(const TypeMeta &Meta) {
        if (Meta.Size <= InlineBytes && Meta.Alignment <= alignof(std::max_align_t)) {
            return InlineStorage;
        }
        Heap = ::operator new(Meta.Size, std::align_val_t{Meta.Alignment});
        return Heap;
    }

    void releaseOwned() noexcept {
        if (Kind == EStorageKind::Value) {
            if (Type && Type->Ops.Destroy && IsConstructed) {
                Type->Ops.Destroy(raw());
            }
            if (Heap) {
                ::operator delete(Heap, std::align_val_t{Type ? Type->Alignment : alignof(std::max_align_t)});
            }
        } else if (Kind == EStorageKind::Shared || Kind == EStorageKind::Unique) {
            if (Release && Payload) {
                Release(Payload);
            }
        }
    }

    void moveFromBox(ValueBox &&Other) noexcept {
        Type = Other.Type;
        Kind = Other.Kind;
        KeepAlive = std::move(Other.KeepAlive);
        Payload = Other.Payload;
        Release = Other.Release;
        Heap = Other.Heap;
        IsConstructed = Other.IsConstructed;
        TrivialSize = Other.TrivialSize;
        IsConstFlag = Other.IsConstFlag;
        if (Kind == EStorageKind::Value && !Heap) {
            memcpyTrivial(InlineStorage, Other.InlineStorage, Other.TrivialSize ? Other.TrivialSize : (Type ? Type->Size : 0));
        }
        Other.Type = nullptr;
        Other.Kind = EStorageKind::Value;
        Other.Payload = nullptr;
        Other.Release = nullptr;
        Other.Heap = nullptr;
        Other.IsConstructed = false;
        Other.TrivialSize = 0;
        Other.IsConstFlag = false;
    }

    void copyFromBox(const ValueBox &Other) {
        if (!Other.hasValue() && Other.Type == nullptr) {
            return;  // 空盒拷贝 = 空盒
        }
        switch (Other.Kind) {
            case EStorageKind::Value:
                if (Other.Type == nullptr) {
                    *this = trivialCopy(Other.raw(), Other.TrivialSize);
                } else {
                    *this = copyFrom(Other.Type, Other.raw());
                }
                break;
            case EStorageKind::Borrow:
                Type = Other.Type;
                Kind = EStorageKind::Borrow;
                Payload = Other.Payload;
                IsConstFlag = Other.IsConstFlag;
                KeepAlive = Other.KeepAlive;
                break;
            case EStorageKind::Shared:
            case EStorageKind::Unique:
            case EStorageKind::Opaque:
                throwInvalidArgumentException(std::source_location::current(),
                                              "reflect: ValueBox of shared/unique payload is not copyable");
        }
    }

    static void memcpyTrivial(void *Dst, const void *Src, size_t Size) {
        if (Size > 0) {
            std::memcpy(Dst, Src, Size);
        }
    }

    const TypeMeta *Type = nullptr;
    EStorageKind Kind = EStorageKind::Value;
    Anchor KeepAlive;
    void *Payload = nullptr;                     // Borrow/Shared/Unique 载荷
    void (*Release)(void *) = nullptr;           // Shared/Unique 载荷释放
    alignas(std::max_align_t) std::byte InlineStorage[InlineBytes];
    void *Heap = nullptr;                        // Value 大对象存储
    bool IsConstructed = false;                  // Value 已构造(含平凡)
    size_t TrivialSize = 0;                      // 平凡载荷字节数(Type 为 null 时)
    bool IsConstFlag = false;
};

} // namespace infra
