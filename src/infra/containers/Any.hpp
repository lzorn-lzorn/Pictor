//
// Created by Administrator on 2026/11/16.
//

#ifndef PICTOR_INFRA_ANY_H
#define PICTOR_INFRA_ANY_H

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <algorithm>

#include <infra/common/Exception.hpp>

// std::bad_cast / std::type_info 声明于 <typeinfo>, 该头文件在任何 RTTI 设置下都可用;
// 只有 typeid / dynamic_cast 这类语言特性才依赖 RTTI, 因此这里始终引入是安全的,
// 也让 doAnyCast 抛出的 std::bad_cast 在 -fno-rtti 下依然可用。
// 抛出经 <infra/common/Exception.hpp> 的 throwBadCastException(): 关闭异常
// (-fno-exceptions) 时终止进程, 而不是静默继续破坏类型安全。
#if defined(__cpp_rtti) || defined(__GXX_RTTI) || (defined(_CPPRTTI) && _CPPRTTI)
#   define HAS_RTTI 1
#else
#   define HAS_RTTI 0
#endif

// @notice 用 __attribute__((visibility("default"))) 让 TypeId 跨动态库唯一.
// @notice MSVC 则没有类似的方式
#if defined(__GNUC__) || defined(__clang__)
#   define ANY_EXPORT __attribute__((visibility("default")))
#else
#   define ANY_EXPORT
#endif

namespace any_detail{
using TypeId_t = const void *;

// std::byte: C++17 起的非整数字节类型。
using Byte = std::byte;

// ---------------------------------------------------------------------------
// TypeId: 无 RTTI 的类型标识 —— 取「每个类型一份」的静态对象地址作为标签。
// inline 静态数据成员跨 TU 经 COMDAT 合并, 保证地址唯一。
// ---------------------------------------------------------------------------
template<typename T>
struct TypeIdTag {
    inline static constexpr char Value{};
};

template<typename T>
ANY_EXPORT TypeId_t getTypeId() noexcept {
    return &TypeIdTag<std::decay_t<T> >::Value;
}

constexpr std::size_t SmallBufferOptimizeSize  = 3 * sizeof(void *);
constexpr std::size_t SmallBufferOptimizeAlign = alignof(void *);

union Storage_t {
    void* Ptr;
    Byte Buffer[SmallBufferOptimizeSize];

    Storage_t() noexcept : Ptr(nullptr) {
    }
};

/* @notice ~Storage_t() {} 是用户提供的析构函数, 会使得 trivially copyable 丢失, 导致之后的 memcpy 是 UB */
static_assert(std::is_trivially_copyable_v<Storage_t>,
              "Storage_t must be trivially copyable to allow memcpy-based swap");

struct VTable_t {
    void (*Destructor)(Storage_t &) noexcept;

    void (*Copy)(Storage_t &, Storage_t const &); // 拷贝构造 / new 可能抛出, 不能标 noexcept
    void (*Move)(Storage_t &, Storage_t &) noexcept;

    const void * (*Cast)(const Storage_t &,
                         TypeId_t
#if HAS_RTTI
                        ,
                         const std::type_info*
#endif
        ) noexcept;

    TypeId_t (*GetTypeId)() noexcept;

    // 整个 Storage_t 是否可安全地 memcpy 交换(见 Ops<T>::CanMemcpy)
    bool CanMemcpy;

#if HAS_RTTI
    const std::type_info & (*GetTypeInfo)() /* noexcept */;
#endif
};

template<typename T>
struct Ops {
    static constexpr bool IsUseSmallBufferOptimize
        = sizeof(T) <= SmallBufferOptimizeSize &&
          alignof(T) <= SmallBufferOptimizeAlign &&
          std::is_nothrow_move_constructible_v<T>;

    // memcpy 整块交换 Storage_t 是否安全:
    //   - 堆分配: 只交换 void* 指针, 对象本身不移动, 恒安全;
    //   - SBO:     仅当 T 本身 trivially copyable 时, 字节搬移才等价于一次合法拷贝。
    // 关键结论: 只有「SBO 且 T 非 trivially copyable」才需要退回到搬移交换。
    static constexpr bool CanMemcpy
        = !IsUseSmallBufferOptimize || std::is_trivially_copyable_v<T>;

    // 析构默认即 noexcept; 显式约束让 Move/Destroy 标 noexcept 是成立的。
    static_assert(std::is_nothrow_destructible_v<T>,
                  "Any 要求 T 的析构为 noexcept(默认即满足)");

    // ---- getPtr ----
    static T *getPtr(Storage_t &Storage) noexcept {
        if constexpr (IsUseSmallBufferOptimize) {
            return std::launder(reinterpret_cast<T *>(Storage.Buffer));
        }
        else {
            return static_cast<T *>(Storage.Ptr);
        }
    }

    static const T *getPtr(Storage_t const &Storage) noexcept {
        if constexpr (IsUseSmallBufferOptimize) {
            return std::launder(reinterpret_cast<const T *>(Storage.Buffer));
        }
        else {
            return static_cast<const T *>(Storage.Ptr);
        }
    }

    // ---- construct ----
    template<typename... Args>
    static void construct(Storage_t &Storage, Args &&... InArgs) {
        if constexpr (IsUseSmallBufferOptimize) {
            std::construct_at(reinterpret_cast<T *>(Storage.Buffer), std::forward<Args>(InArgs)...);
        }
        else {
            Storage.Ptr = new T(std::forward<Args>(InArgs)...);
        }
    }

    // ---- destroy ----
    static void destroy(Storage_t &Storage) noexcept {
        if constexpr (IsUseSmallBufferOptimize) {
            std::destroy_at(getPtr(Storage));
        }
        else {
            delete static_cast<T *>(Storage.Ptr);
        }
    }

    // ---- copy (可能抛出) ----
    static void copy(Storage_t &Dst, Storage_t const &Src) {
        if constexpr (IsUseSmallBufferOptimize) {
            std::construct_at(reinterpret_cast<T *>(Dst.Buffer), *getPtr(Src));
        }
        else {
            Dst.Ptr = new T(*getPtr(Src));
        }
    }

    // ---- move (noexcept) ----
    static void move(Storage_t &Dst, Storage_t &Src) noexcept {
        if constexpr (IsUseSmallBufferOptimize) {
            // SBO 无法像堆分配那样"偷指针", 只能搬移构造到 Dst, 并立刻结束源对象生命周期;
            // 否则源对象(即便已搬移)的析构永远不会被调用, 造成资源泄漏。
            // 搬移构造是 noexcept 的(由 IsUseSmallBufferOptimize 保证), 析构也是 noexcept。
            std::construct_at(reinterpret_cast<T *>(Dst.Buffer), std::move(*getPtr(Src)));
            std::destroy_at(getPtr(Src));
        }
        else {
            Dst.Ptr = Src.Ptr;
            Src.Ptr = nullptr;
        }
    }

    // ---- cast ----
    static const void *cast(Storage_t const &Storage,
                            TypeId_t Id
#if HAS_RTTI
                           ,
                            const std::type_info* QueryTypeInfo
#endif
        ) noexcept {
        if (Id == any_detail::getTypeId<T>()) {
            return getPtr(Storage);
        }
#if HAS_RTTI
        if (QueryTypeInfo && *QueryTypeInfo == typeid(T)) {
            return getPtr(Storage);
        }
#endif
        return nullptr;
    }

    static TypeId_t getTypeId() noexcept {
        return any_detail::getTypeId<T>();
    }

#if HAS_RTTI
    static const std::type_info &getTypeInfo() /* noexcept */ {
        return typeid(T);
    }
#endif
};

// 每类型一份的虚表（inline 静态数据成员，跨 TU 唯一）。
template<typename T>
struct VTableFor {
    inline static constexpr VTable_t Value = {
        &Ops<T>::destroy,
        &Ops<T>::copy,
        &Ops<T>::move,
        &Ops<T>::cast,
        &Ops<T>::getTypeId,
        Ops<T>::CanMemcpy,
#if HAS_RTTI
        &Ops<T>::getTypeInfo,
#endif
    };
};
} // namespace any_detail

class Any {
    using Storage_t = any_detail::Storage_t;
    using VTable_t  = any_detail::VTable_t;
    using TypeId_t  = any_detail::TypeId_t;

    Storage_t Storage;
    VTable_t const* VTable = nullptr;

public:
    Any() noexcept = default;

    Any(const Any &Other) : VTable(Other.VTable) {
        if (VTable) {
            VTable->Copy(Storage, Other.Storage);
        }
    }

    Any(Any &&Other) noexcept : VTable(Other.VTable) {
        if (VTable) {
            VTable->Move(Storage, Other.Storage);
            Other.VTable = nullptr;
        }
    }

    ~Any() {
        if (VTable) {
            VTable->Destructor(Storage);
        }
    }

    template<typename T, typename DT = std::decay_t<T> >
        requires (!std::is_same_v<DT, Any> && std::is_copy_constructible_v<DT>)
    explicit Any(T &&Value) // 构造可能抛出(拷贝构造 / 堆分配), 不能标 noexcept
    {
        any_detail::Ops<DT>::construct(Storage, std::forward<T>(Value));
        VTable = &any_detail::VTableFor<DT>::Value;
    }

    template<typename T, typename... Args>
    explicit Any(std::in_place_type_t<T>, Args &&... ConstructParams) {
        using DT = std::decay_t<T>;
        static_assert(std::is_copy_constructible_v<DT>, "Type must be copy constructible");
        any_detail::Ops<DT>::construct(Storage, std::forward<Args>(ConstructParams)...);
        VTable = &any_detail::VTableFor<DT>::Value;
    }

    template<typename T, typename U, typename... Args>
    explicit Any(std::in_place_type_t<T>, std::initializer_list<U> InitParamList, Args &&... ConstructParams) {
        using DT = std::decay_t<T>;
        static_assert(std::is_copy_constructible_v<DT>, "Type must be copy constructible");
        any_detail::Ops<DT>::construct(Storage, InitParamList, std::forward<Args>(ConstructParams)...);
        VTable = &any_detail::VTableFor<DT>::Value;
    }

    Any &operator=(const Any &Other) {
        if (this != &Other) {
            Any Tmp(Other); // 可能抛出, 失败则 *this 保持不变(强异常安全)
            swap(Tmp);
        }
        return *this;
    }

    Any &operator=(Any &&Other) noexcept {
        if (this != &Other) {
            reset();
            if (Other.VTable) {
                Other.VTable->Move(Storage, Other.Storage);
                VTable       = Other.VTable;
                Other.VTable = nullptr;
            }
        }
        return *this;
    }

    template<class T, class DT = std::decay_t<T> >
        requires (!std::is_same_v<DT, Any> && std::is_copy_constructible_v<DT>)
    Any &operator=(T &&Value) {
        Any Tmp(std::forward<T>(Value));
        swap(Tmp);
        return *this;
    }

    template<class T, class... Args>
    std::decay_t<T> &emplace(Args &&... ConstructParams) {
        using DT = std::decay_t<T>;
        static_assert(std::is_copy_constructible_v<DT>, "Type must be copy constructible");
        reset();
        any_detail::Ops<DT>::construct(Storage, std::forward<Args>(ConstructParams)...);
        VTable = &any_detail::VTableFor<DT>::Value;
        return *any_detail::Ops<DT>::getPtr(Storage);
    }

    template<class T, class U, class... Args>
    std::decay_t<T> &emplace(std::initializer_list<U> InitParamList, Args &&... ConstructParams) {
        using DT = std::decay_t<T>;
        static_assert(std::is_copy_constructible_v<DT>, "Type must be copy constructible");
        reset();
        any_detail::Ops<DT>::construct(Storage, InitParamList, std::forward<Args>(ConstructParams)...);
        VTable = &any_detail::VTableFor<DT>::Value;
        return *any_detail::Ops<DT>::getPtr(Storage);
    }

    void reset() noexcept {
        if (VTable) {
            VTable->Destructor(Storage);
            VTable = nullptr;
        }
    }

    void swap(Any &Other) noexcept {
        if (this == &Other) {
            return;
        }

        // 快速路径: 两侧都允许字节级交换时, 直接 memcpy 整个 Storage_t, 不触碰存储对象本身。
        // 只有「SBO 且 T 非 trivially copyable」才落到搬移路径, 规避字节搬移造成的生命周期 UB。
        if (CanMemcpySwap() && Other.CanMemcpySwap()) {
            Storage_t Tmp;
            std::memcpy(&Tmp, &Storage, sizeof(Storage_t));
            std::memcpy(&Storage, &Other.Storage, sizeof(Storage_t));
            std::memcpy(&Other.Storage, &Tmp, sizeof(Storage_t));
            std::swap(VTable, Other.VTable);
            return;
        }

        // 兜底路径: 通过搬移实现交换, 对任意类型(含 SBO 非 trivially copyable)都正确。
        Any Tmp(std::move(*this));
        *this = std::move(Other);
        Other = std::move(Tmp);
    }

    [[nodiscard]] bool hasValue() const noexcept {
        return VTable != nullptr;
    }

    explicit operator bool() const noexcept {
        return hasValue();
    }

    [[nodiscard]] TypeId_t getTypeId() const noexcept {
        return VTable ? VTable->GetTypeId() : nullptr;
    }

#if HAS_RTTI
    [[nodiscard]] const std::type_info &type() const noexcept {
        return VTable ? VTable->GetTypeInfo() : typeid(void);
    }
#endif

    template<typename Ty>
    const std::decay_t<Ty> *castPtr() const noexcept {
        using DT = std::decay_t<Ty>;
        if (!VTable)
            return nullptr;
        const void* P = VTable->Cast(Storage,
                                     any_detail::getTypeId<DT>()
#if HAS_RTTI
                                    ,
                                     &typeid(DT)
#endif
                                    );
        return static_cast<const DT *>(P);
    }

    template<typename Ty>
    std::decay_t<Ty> *castPtr() noexcept {
        return const_cast<std::decay_t<Ty> *>(static_cast<const Any *>(this)->castPtr<Ty>());
    }

private:
    [[nodiscard]] bool CanMemcpySwap() const noexcept {
        // 空 Any 的 Storage 只是 null 指针, 字节交换安全; 否则看该类型对应的存储策略。
        return !VTable || VTable->CanMemcpy;
    }
};

inline void swap(Any &A, Any &B) noexcept {
    A.swap(B);
}

template<class T>
const std::decay_t<T> *doAnyCast(const Any* A) noexcept {
    return A ? A->castPtr<T>() : nullptr;
}

template<class T>
std::decay_t<T> *doAnyCast(Any* A) noexcept {
    return A ? A->castPtr<T>() : nullptr;
}

template<class T>
std::decay_t<T> doAnyCast(const Any &A) {
    auto* Ptr = A.castPtr<std::decay_t<T> >();
    if (!Ptr) {
        throwBadCastException();
    }
    return *Ptr;
}

template<class T>
std::decay_t<T> doAnyCast(Any &A) {
    auto* Ptr = A.castPtr<std::decay_t<T> >();
    if (!Ptr) {
        throwBadCastException();
    }
    return *Ptr;
}

template<class T>
std::decay_t<T> doAnyCast(Any &&A) {
    auto* Ptr = A.castPtr<std::decay_t<T> >();
    if (!Ptr) {
        throwBadCastException();
    }
    return std::move(*Ptr);
}

template<class T, class... Args>
Any makeAny(Args &&... ConsturctParams) {
    return Any(std::in_place_type_t<T>(), std::forward<Args>(ConsturctParams)...);
}

template<class T, class U, class... Args>
Any makeAny(std::initializer_list<U> InitParamList, Args &&... ConsturctParams) {
    return Any(std::in_place_type_t<T>(), InitParamList, std::forward<Args>(ConsturctParams)...);
}

#endif //PICTOR_INFRA_ANY_H
