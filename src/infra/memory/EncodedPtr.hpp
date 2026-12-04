//
// EncodedPtr.hpp — 托管编码指针(H2/B2, 可选)
//
// 面向"句柄式托管对象模型"的用户指针编码: 句柄持有的是按进程随机盐混淆后的
// 比特位, 只有经 decode 才能还原真实地址. 悬挂句柄/外来句柄解码出的地址无法
// 被分配器反查归属, 释放时由引擎失败关闭(ValidationError), 而非把自由链
// 导向任意地址.
//
// 重要约束:
//   * 编码只在本 API 边界往返, 【不可】接入全局 operator new —— 编译器把
//     operator new 的返回值直接当地址解引用, 编码会破坏一切直接解引用;
//   * releaseEncoded 负责析构 + 释放; EncodedPtr::release() 仅归还内存不析构
//     (适用于平凡类型或已手动析构的场景);
//   * 编码强度 = 盐的保密性: 属"防误用 + 延缓利用", 不是密码学保证.
//
#ifndef PICTOR_ENCODEDPTR_HPP
#define PICTOR_ENCODEDPTR_HPP

#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>

#include <infra/memory/MemoryAllocator.hpp>

namespace infra {

template<typename T>
class EncodedPtr {
public:
    EncodedPtr() noexcept = default;

    /** @brief 解码并返回真实指针(每次访问的边界解码). */
    [[nodiscard]] T *get() const noexcept { return decode(); }

    [[nodiscard]] T *operator->() const noexcept { return get(); }

    [[nodiscard]] T &operator*() const noexcept { return *get(); }

    [[nodiscard]] explicit operator bool() const noexcept { return Encoded != 0; }

    /** @brief 仅归还内存, 不调用析构(平凡类型或已手动析构的场景). */
    void release() noexcept {
        T *Ptr = get();
        if (Ptr) {
            AllocatorFacade::deallocate(Ptr, sizeof(T), alignof(T));
        }
        Encoded = 0;
    }

    /** @brief 丢弃句柄但不释放(所有权已转移). */
    void reset() noexcept { Encoded = 0; }

private:
    friend struct EncodedPtrFactory;

    std::uintptr_t Encoded = 0;

    explicit EncodedPtr(T *Raw) noexcept { Encoded = encode(Raw); }

    [[nodiscard]] static std::uintptr_t key() noexcept {
        return SecurityContext::instance().Salt;
    }

    [[nodiscard]] static std::uintptr_t encode(T *Raw) noexcept {
        return reinterpret_cast<std::uintptr_t>(Raw) ^ key();
    }

    [[nodiscard]] T *decode() const noexcept {
        return reinterpret_cast<T *>(Encoded ^ key());
    }
};

struct EncodedPtrFactory {
    template<typename T, typename... Params>
    [[nodiscard]] static EncodedPtr<T> make(Params &&...Args) {
        void *Raw = AllocatorFacade::allocate(sizeof(T), alignof(T), 0, false, false);
        T *   Obj = new (Raw) T(std::forward<Params>(Args)...);
        return EncodedPtr<T>(Obj);
    }

    template<typename T>
    [[nodiscard]] static EncodedPtr<T> allocateArray(const size_t Count) {
        const size_t Bytes = sizeof(T) * (Count ? Count : 1);
        void *       Raw   = AllocatorFacade::allocate(Bytes, alignof(T));
        return EncodedPtr<T>(static_cast<T *>(Raw));
    }

    template<typename T>
    static void releaseArray(EncodedPtr<T> &Ptr, const size_t Count) {
        T *Raw = Ptr.get();
        if (!Raw) {
            return;
        }
        for (size_t I = 0; I < Count; ++I) {
            Raw[I].~T();
        }
        AllocatorFacade::deallocate(Raw, sizeof(T) * (Count ? Count : 1), alignof(T));
        Ptr.reset();
    }
};

/** @brief 构造托管编码对象(等价 new T(args), 但句柄编码). */
template<typename T, typename... Params>
[[nodiscard]] EncodedPtr<T> makeEncoded(Params &&...Args) {
    return EncodedPtrFactory::make<T>(std::forward<Params>(Args)...);
}

/** @brief 分配 Count 个 T 的托管编码数组(不构造). */
template<typename T>
[[nodiscard]] EncodedPtr<T> allocateEncoded(const size_t Count = 1) {
    return EncodedPtrFactory::allocateArray<T>(Count);
}

/** @brief 析构 Count 个元素并释放编码数组. */
template<typename T>
void releaseEncoded(EncodedPtr<T> &Ptr, const size_t Count = 1) {
    EncodedPtrFactory::releaseArray<T>(Ptr, Count);
}

} // namespace infra

#endif // PICTOR_ENCODEDPTR_HPP
