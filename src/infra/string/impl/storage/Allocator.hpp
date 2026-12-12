//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_INFRA_ALLOCATOR_HPP
#define PICTOR_INFRA_ALLOCATOR_HPP

/**
 * @file Allocator.hpp
 * @brief 类型擦除分配器: BasicString 的分配器是运行时属性, 不进模板参数。
 *
 * 若分配器进模板参数, 每种分配器将实例化出一类互不兼容的字符串类型,
 * 导致接口全模板化与 ABI 断裂。分配/释放本身是慢路径, 一次间接调用可忽略;
 * SSO 路径完全不触碰分配器。分配器随"值"传递(存于堆块前缀), 拷贝/移动沿袭源块。
 */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#if defined(_MSC_VER)
#  include <malloc.h> // _aligned_malloc / _aligned_free
#endif

namespace infra{
/**
 * @brief 分配器接口: 引擎分配器(帧分配器/池/arena)适配为两个函数指针 + 实例句柄
 * @note Alignment 恒为 2 的幂; ByteCount 不含额外头部(由调用方计算)
 */
struct AllocatorOps {
    void *(*Allocate)(void *Self, std::size_t ByteCount, std::size_t Alignment);

    void (*Deallocate)(void *Self, void *Ptr, std::size_t ByteCount, std::size_t Alignment);

    void *Self;
};

/**
 * @brief 默认系统分配器: 对齐分配
 * @param Self 分配器实例句柄; 系统分配器不使用
 * @param ByteCount 分配的字节数; 0 返回 nullptr
 * @param Alignment 对齐值; 必须为 2 的幂
 * @return 对齐后的内存地址; 失败返回 nullptr
 */
inline void *systemAllocate(void *Self, std::size_t ByteCount, std::size_t Alignment) {
    (void) Self;
#if defined(_MSC_VER)
    return _aligned_malloc(ByteCount, Alignment);
#elif defined(__unix__) || defined(__APPLE__) || defined(__ANDROID__)
    void *Ptr = nullptr;
    if (posix_memalign(&Ptr, Alignment, ByteCount) != 0) {
        return nullptr;
    }
    return Ptr;
#else
    // 兜底: 超额分配后手工对齐, 对齐地址前一个指针位保存原始指针
    if (ByteCount == 0) {
        return nullptr;
    }
    void *Raw = std::malloc(ByteCount + Alignment + sizeof(void *));
    if (!Raw) {
        return nullptr;
    }
    std::uintptr_t Address            = reinterpret_cast<std::uintptr_t>(Raw) + Alignment + sizeof(void *);
    Address                           &= ~static_cast<std::uintptr_t>(Alignment - 1);
    void *Aligned                     = reinterpret_cast<void *>(Address);
    static_cast<void **>(Aligned)[-1] = Raw;
    return Aligned;
#endif
}

/**
 * @brief 默认系统分配器: 对齐释放(与 systemAllocate 配对)
 * @param Self 分配器实例句柄; 系统分配器不使用
 * @param Ptr systemAllocate 返回的地址; nullptr 安全
 * @param ByteCount 分配时的字节数(用于对账与内存追踪)
 * @param Alignment 分配时的对齐值
 */
inline void systemDeallocate(void *Self, void *Ptr, std::size_t ByteCount, std::size_t Alignment) {
    (void) Self;
    (void) ByteCount;
    (void) Alignment;
    if (!Ptr) {
        return;
    }
#if defined(_MSC_VER)
    _aligned_free(Ptr);
#elif defined(__unix__) || defined(__APPLE__) || defined(__ANDROID__)
    std::free(Ptr);
#else
    std::free(static_cast<void **>(Ptr)[-1]);
#endif
}

/**
 * @return 默认分配器 ops(系统对齐分配)
 */
inline AllocatorOps defaultAllocatorOps() {
    AllocatorOps Ops = {&systemAllocate, &systemDeallocate, nullptr};
    return Ops;
}

// 分配失败处理: 默认打印并终止; 引擎可注入自定义钩子(如崩溃上报)。
// 全局对象 → G- 前缀; 经函数内静态持有以规避跨 TU 的 ODR 问题。

using AllocFailureHandler = void (*)();

inline AllocFailureHandler &allocFailureHandlerRef() {
    static AllocFailureHandler GAllocFailureHandler = nullptr;
    return GAllocFailureHandler;
}

/**
 * @brief 注入全局分配失败钩子
 * @param Handler 失败时回调; nullptr 恢复默认行为(打印 + abort)
 */
inline void setAllocFailureHandler(AllocFailureHandler Handler) {
    allocFailureHandlerRef() = Handler;
}

/**
 * @brief 报告分配失败: 调用全局钩子; 默认打印并终止
 * @note try* 系列接口不调用本函数, 而是返回失败让调用方恢复;
 *       非 try 系列在本函数【返回】(自定义钩子记录后返回)之后, 调用方必须以
 *       异常终止当前操作 —— 库内统一抛 std::bad_alloc / std::length_error,
 *       绝不带着空指针继续写入。
 */
inline void reportAllocFailure() {
    AllocFailureHandler Handler = allocFailureHandlerRef();
    if (Handler) {
        Handler();
        return;
    }
    std::fputs("infra::AllocatorOps: 内存分配失败\n", stderr);
    std::abort();
}
} // namespace infra

#endif //PICTOR_INFRA_ALLOCATOR_HPP
