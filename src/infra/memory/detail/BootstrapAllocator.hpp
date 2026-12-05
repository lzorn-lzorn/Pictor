//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_BOOTSTRAPALLOCATOR_HPP
#define PICTOR_BOOTSTRAPALLOCATOR_HPP
#include <infra/common/Exception.hpp>

#include <atomic>
#include <cstddef>
#include <mutex>

namespace pictor::infra::impl{
constexpr size_t DefaultChunkBytes = 1024 * 1024; // 默认块大小：1 MiB. 既能摊销 syscall 成本,又不至于过大浪费.
constexpr size_t MinChunkBytes     = 64 * 1024;   // 最小块：64 KiB. 避免小请求触发过小的块.


class BootstrapArena {
    struct Chunk {
        std::byte* Data;                            // 可分配区起始
        size_t Capacity;                            // 可分配字节数
        Chunk* Next;                                // 上一块（链表头插入）
        std::atomic<size_t> Offset = { 0 };  // 已使用字节数（相对 Data）
    };

public:
    [[nodiscard]] static BootstrapArena& self() noexcept
    {
        static BootstrapArena Instance;
        return Instance;
    }

    BootstrapArena(const BootstrapArena&) = delete;
    BootstrapArena& operator=(const BootstrapArena&) = delete;

    [[nodiscard]] void* allocate(size_t Size, size_t Alignment) noexcept;

    void deallocate(void* Pointer, size_t Size) noexcept {
        (void)Pointer;
        (void)Size;
    }

    [[nodiscard]] size_t getTotalCapacity() const noexcept
    {
        return TotalCapacity.load(std::memory_order_relaxed);
    }
    [[nodiscard]] size_t getUsedBytes() const noexcept
    {
        return UsedBytes.load(std::memory_order_relaxed);
    }

private:
    BootstrapArena() noexcept = default;
    ~BootstrapArena() noexcept = default;

    [[nodiscard]] bool growArena(size_t MinBytes) noexcept;


    std::mutex GrowMutex              = {};               // 仅保护 growArena
    std::atomic<Chunk *> CurrentChunk = {nullptr}; // 当前用于 bump 的块
    Chunk* ChunkList                  = {nullptr};        // 所有已分配块（仅诊断用）
    std::atomic<size_t> TotalCapacity = {0};
    std::atomic<size_t> UsedBytes     = {0};
};

// @note: 单调内存分配, 只分配不释放
// 低地址 ─────────────────────────────────────> 高地址
// [ 分配1 ][ 分配2 ][ 分配3 ][ 空闲 ][ 未提交 ]
//                                        ^
//                                      Offset
template <typename T>
class BootstrapAllocator {
public:
    using value_type = T;

    BootstrapAllocator() noexcept = default;

    template <typename U>
    BootstrapAllocator(BootstrapAllocator<U> const &) noexcept {
    }

    [[nodiscard]] static T *allocate(std::size_t N) noexcept(!GHasExceptionsFeature) {
        if (N > SIZE_MAX / sizeof(T)) {
            throwBadAllocException();
        }
        void* Ptr = BootstrapArena::self().allocate(N * sizeof(T), alignof(T));
        if (!Ptr) {
            throwBadAllocException();
        }
        return static_cast<T *>(Ptr);
    }

    static void deallocate(T*, std::size_t) noexcept {
    }

    template<typename U>
    [[nodiscard]] bool operator==(const BootstrapAllocator<U> &) const noexcept {
        return true;
    }

    template<typename U>
    [[nodiscard]] bool operator!=(const BootstrapAllocator<U> &) const noexcept {
        return false;
    }
};

}




#endif //PICTOR_BOOTSTRAPALLOCATOR_HPP
