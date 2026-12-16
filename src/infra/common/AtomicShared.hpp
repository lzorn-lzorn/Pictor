#ifndef PICTOR_ATOMIC_SHARED_HPP
#define PICTOR_ATOMIC_SHARED_HPP

#include <memory>
#include <mutex>
#include <utility>

namespace infra{

/**
 * @brief 原子共享指针快照容器(短互斥保护, 与 MemoryCommon.hpp 中观测者快照
 *        同一方案). 读方 load 得到独立副本后可在锁外安全使用, 写方 store
 *        替换快照; 旧快照的销毁延迟到所有 load 出的副本释放.
 * @note  libc++ 22 等工具链未实现 std::atomic<std::shared_ptr> (C++20 P0718),
 *        故用互斥实现; store/load 保留 std::memory_order 形参仅为与
 *        std::atomic<std::shared_ptr> 调用点兼容(内部由互斥提供全序, 该形参被忽略).
 */
template <typename T>
class AtomicShared
{
public:
    using value_type = T;

    AtomicShared() noexcept = default;

    explicit AtomicShared(std::shared_ptr<T> Initial) noexcept
        : Pointer(std::move(Initial))
    {
    }

    AtomicShared(const AtomicShared&) = delete;
    AtomicShared& operator=(const AtomicShared&) = delete;
    AtomicShared(AtomicShared&&) = delete;
    AtomicShared& operator=(AtomicShared&&) = delete;

    void store(std::shared_ptr<T> Desired, std::memory_order = std::memory_order_seq_cst) noexcept
    {
        std::lock_guard Lock(Mutex);
        Pointer = std::move(Desired);
    }

    [[nodiscard]] std::shared_ptr<T> load(std::memory_order = std::memory_order_seq_cst) const noexcept
    {
        std::lock_guard Lock(Mutex);
        return Pointer;
    }

private:
    mutable std::mutex Mutex;
    std::shared_ptr<T> Pointer;
};

} // namespace infra

#endif // PICTOR_ATOMIC_SHARED_HPP
