/**
 * @file FlatHashTable.hpp
 * @brief 扁平（开放寻址）哈希映射：在不需要迭代顺序稳定时，作为 LinkedHashTable
 *        最快的直接替代。
 *
 *   * 值内联存放在一个连续槽位数组中（无逐节点分配、无指针追踪）。查找采用
 *     线性探测，并通过 7 位 SIMD 指纹组加速，与 LinkedHashTable 完全一致。
 *   * insert/tryEmplace 直接在找到的空槽中构造值：零逐元素分配。删除采用
 *     向后移位（backward-shift deletion），搬移值以保持探测簇连续（无墓碑、
 *     无释放）。
 *   * 迭代按内存顺序遍历槽位数组（顺序未指定，与插入顺序不同）。按扁平映射
 *     的约定，insert（重哈希）与 erase 会使迭代器失效。
 *   * @warning 与 std::unordered_map 不同：向后移位删除会搬移同探测簇内的
 *     其他元素，因此 erase 不仅使被删元素的引用/指针失效，同簇其他元素的
 *     引用/指针同样失效。需要 std 级引用稳定性时请使用 LinkedHashTable。
 *   * 键必须可移动或可拷贝，以便移位删除/重哈希能搬移它们。
 *   * 默认构造为惰性空状态（零分配），首次插入时才分配存储；rehash() 可按需
 *     收缩，空表 rehash(0) 完全释放存储。
 *   * 当 Hash 与 KeyEqual 均声明 is_transparent（如 infra::hash::TransparentHash
 *     配合 std::equal_to<>）时，find/contains/at/count/equal_range/erase/
 *     insertOrAssign/getBucket 支持异构键查找，无需构造临时 key。
 *
 * 公共接口、命名约定以及与 std/range 的互操作点均与 LinkedHashTable 一致。
 * 用户哈希经过 splitmix64/murmur3 终结器，使弱哈希（例如恒等 std::hash<size_t>）
 * 保持良好分布。
 */

#ifndef PICTOR_FLATHASHTABLE_H
#define PICTOR_FLATHASHTABLE_H

#include <infra/common/SIMDControlByte.hpp>
#include <infra/common/Exception.hpp>
#include <infra/containers/impl/HashTableCommon.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace infra{

template<
    typename Key,
    typename T,
    typename Hash = std::hash<Key>,
    typename KeyEqual = std::equal_to<Key>,
    typename Allocator = EngineAllocator<std::pair<const Key, T>>>
class FlatHashTable {
    // 槽位即真实 value_type(pair<const Key, T>): 迭代器直接返回其引用,
    // 不存在 pair<Key,T> 与 pair<const Key,T> 之间的 reinterpret_cast 别名
    // (两者在 C++23 下并非 layout-compatible, 原技巧属类型混淆 UB).
    // Key 为 const 的代价是槽位不能整体赋值 —— 移位删除/重哈希一律经
    // construct/destroy + 移动(或拷贝)构造完成, 值更新只走 slot.second.
    using value_type = std::pair<const Key, T>;

    using SlotAllocator    = typename std::allocator_traits<Allocator>::template rebind_alloc<value_type>;
    using SlotAllocTraits  = std::allocator_traits<SlotAllocator>;
    using GroupAllocator   = typename std::allocator_traits<SlotAllocator>::template rebind_alloc<SIMDControlByte>;
    using GroupAllocTraits = std::allocator_traits<GroupAllocator>;

    using PropagateOnCopyAssignment = typename SlotAllocTraits::propagate_on_container_copy_assignment;
    using PropagateOnMoveAssignment = typename SlotAllocTraits::propagate_on_container_move_assignment;
    using PropagateOnSwap           = typename SlotAllocTraits::propagate_on_container_swap;

    static constexpr size_t GroupSize = SIMDControlByte::GroupSize; // 16
    using MaskType                    = SIMDControlByte::MaskType;

public:
    using key_type        = Key;
    using mapped_type     = T;
    using size_type       = size_t;
    using difference_type = std::ptrdiff_t;
    using hasher          = Hash;
    using key_equal       = KeyEqual;
    using allocator_type  = Allocator;
    using reference       = value_type &;
    using const_reference = const value_type &;
    using pointer         = typename SlotAllocTraits::pointer;
    using const_pointer   = typename SlotAllocTraits::const_pointer;

    // -------------------------------------------------------------- 迭代器
    // 按内存顺序迭代被占用的槽位。insert 与 erase 可能使迭代器失效（扁平映射约定）。
    template<bool IsConst>
    class Iterator {
        friend class FlatHashTable;
        template<bool>
        friend class Iterator;

        using OwnerPtr = std::conditional_t<IsConst, const FlatHashTable *, FlatHashTable *>;
        using SlotPtr  = std::conditional_t<IsConst, const value_type *, value_type *>;

        OwnerPtr Owner  = nullptr;
        SlotPtr Current = nullptr;

        explicit Iterator(OwnerPtr InOwner, SlotPtr InCurrent) noexcept
            : Owner(InOwner),
              Current(InCurrent) {
        }

        // 组级跳过: 整组 16 槽全空时一次越过一组(容量恒为 16 的倍数, 组边界与
        // 数组边界严格对齐), 稀疏表迭代不再逐槽标量扫描。
        void skipEmptyForward() noexcept {
            if (!Owner->Slots) [[unlikely]] {
                return;
            }
            const SlotPtr End = Owner->Slots + Owner->BucketCount;
            while (Current != End) {
                const size_type I = static_cast<size_type>(Current - Owner->Slots);
                if ((I & (GroupSize - 1)) == 0 &&
                    Owner->Groups[I / GroupSize].matchEmpty() == MaskType{0xFFFF}) {
                    Current += GroupSize;
                    continue;
                }
                if (Owner->isOccupiedSlot(I)) {
                    return;
                }
                ++Current;
            }
        }

        void skipEmptyBackward() noexcept {
            if (!Owner->Slots) [[unlikely]] {
                return;
            }
            while (Current != Owner->Slots) {
                const size_type I = static_cast<size_type>(Current - Owner->Slots);
                if (Owner->isOccupiedSlot(I)) {
                    return;
                }
                // 空槽: Current 位于组首且上一组全空时整组回退, 否则退一槽。
                if ((I & (GroupSize - 1)) == 0 &&
                    I / GroupSize != 0 &&
                    Owner->Groups[I / GroupSize - 1].matchEmpty() == MaskType{0xFFFF}) {
                    Current -= GroupSize;
                    continue;
                }
                --Current;
            }
        }

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept  = std::bidirectional_iterator_tag;
        using value_type        = typename FlatHashTable::value_type;
        using difference_type   = typename FlatHashTable::difference_type;
        using pointer           = std::conditional_t<IsConst, const value_type *, value_type *>;
        using reference         = std::conditional_t<IsConst, const value_type &, value_type &>;

        Iterator() = default;

        template<bool OtherConst>
            requires (IsConst && !OtherConst)
        Iterator(const Iterator<OtherConst> &Other) noexcept
            : Owner(Other.Owner),
              Current(Other.Current) {
        }

        reference operator*() const {
            return *Current;
        }

        pointer operator->() const {
            return std::addressof(operator*());
        }

        Iterator &operator++() noexcept {
            ++Current;
            skipEmptyForward();
            return *this;
        }

        Iterator operator++(int) noexcept {
            Iterator Tmp = *this;
            ++*this;
            return Tmp;
        }

        Iterator &operator--() noexcept {
            --Current;
            skipEmptyBackward();
            return *this;
        }

        Iterator operator--(int) noexcept {
            Iterator Tmp = *this;
            --*this;
            return Tmp;
        }

        template<bool OtherConst>
        bool operator==(const Iterator<OtherConst> &Other) const noexcept {
            return Current == Other.Current;
        }

        template<bool OtherConst>
        bool operator!=(const Iterator<OtherConst> &Other) const noexcept {
            return !(*this == Other);
        }
    };

    using iterator               = Iterator<false>;
    using const_iterator         = Iterator<true>;
    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    // 局部迭代器 --------------------------------------------------------
    // 迭代 home slot 为 N 的元素（前向迭代器，与 LinkedHashTable 的桶迭代器一致）。
    template<bool IsConst>
    class LocalIterator {
        friend class FlatHashTable;
        template<bool>
        friend class LocalIterator;

        using OwnerPtr = std::conditional_t<IsConst, const FlatHashTable *, FlatHashTable *>;
        using SlotPtr  = std::conditional_t<IsConst, const value_type *, value_type *>;

        OwnerPtr Owner        = nullptr;
        SlotPtr Current       = nullptr;
        size_type BucketIndex = 0;

        explicit LocalIterator(OwnerPtr InOwner, SlotPtr InCurrent, size_type InBucket) noexcept
            : Owner(InOwner),
              Current(InCurrent),
              BucketIndex(InBucket) {
        }

        // homeOfSlot 会调用用户哈希: 不标 noexcept, 哈希异常按容器哈希策略传播
        // (无异常构建下由 static_assert 强制哈希 nothrow)。
        void advanceToMatch() {
#if !HAS_EXCEPTIONS
            static_assert(std::is_nothrow_invocable_v<Hash &, const Key &>,
                          "local bucket iteration requires noexcept hashKey when exceptions are disabled");
#endif
            if (!Owner->Slots) [[unlikely]] {
                return;
            }
            const SlotPtr End = Owner->Slots + Owner->BucketCount;
            while (Current != End) {
                const size_type I = static_cast<size_type>(Current - Owner->Slots);
                // 全空组不可能含 home slot 命中: 整组跳过。
                if ((I & (GroupSize - 1)) == 0 &&
                    Owner->Groups[I / GroupSize].matchEmpty() == MaskType{0xFFFF}) {
                    Current += GroupSize;
                    continue;
                }
                if (Owner->isOccupiedSlot(I) && Owner->homeOfSlot(I) == BucketIndex) {
                    return;
                }
                ++Current;
            }
        }

    public:
        using iterator_category = std::forward_iterator_tag;
        using iterator_concept  = std::forward_iterator_tag;
        using value_type        = typename FlatHashTable::value_type;
        using difference_type   = typename FlatHashTable::difference_type;
        using pointer           = std::conditional_t<IsConst, const value_type *, value_type *>;
        using reference         = std::conditional_t<IsConst, const value_type &, value_type &>;

        LocalIterator() = default;

        template<bool OtherConst>
            requires (IsConst && !OtherConst)
        LocalIterator(const LocalIterator<OtherConst> &Other) noexcept
            : Owner(Other.Owner),
              Current(Other.Current),
              BucketIndex(Other.BucketIndex) {
        }

        reference operator*() const {
            return *Current;
        }

        pointer operator->() const {
            return std::addressof(operator*());
        }

        LocalIterator &operator++() {
            ++Current;
            advanceToMatch();
            return *this;
        }

        LocalIterator operator++(int) {
            LocalIterator Tmp = *this;
            ++*this;
            return Tmp;
        }

        template<bool OtherConst>
        bool operator==(const LocalIterator<OtherConst> &Other) const noexcept {
            return Owner == Other.Owner && Current == Other.Current;
        }

        template<bool OtherConst>
        bool operator!=(const LocalIterator<OtherConst> &Other) const noexcept {
            return !(*this == Other);
        }
    };

    using local_iterator       = LocalIterator<false>;
    using const_local_iterator = LocalIterator<true>;

    // 构造 ---------------------------------------------------------
    // 默认构造为惰性空状态(BucketCount == 0, 零分配), 首次插入时分配;
    // BucketHint > 0 时按提示容量立即分配。
    FlatHashTable()
        : FlatHashTable(0, Hash{}, KeyEqual{}, Allocator{}) {
    }

    explicit FlatHashTable(
        size_type BucketHint,
        const Hash &Hasher     = Hash{},
        const KeyEqual &Equal  = KeyEqual{},
        const Allocator &Alloc = Allocator{})
        : Hasher(Hasher),
          Equal(Equal),
          Alloc(Alloc) {
        if (BucketHint != 0) {
            allocateStorage(BucketHint);
        }
    }

    FlatHashTable(const FlatHashTable &Other)
        : Hasher(Other.Hasher),
          Equal(Other.Equal),
          Alloc(Other.Alloc) {
        copyFrom(Other);
    }

    FlatHashTable(FlatHashTable &&Other) noexcept(
        std::allocator_traits<Allocator>::is_always_equal::value)
        : Hasher(std::move(Other.Hasher)),
          Equal(std::move(Other.Equal)),
          Alloc(std::move(Other.Alloc)) {
        stealFrom(std::move(Other));
    }

    ~FlatHashTable() {
        clear();
        deallocateStorage();
    }

    FlatHashTable &operator=(const FlatHashTable &Other) {
        if (this == &Other) {
            return *this;
        }
        copyAssignImpl(Other);
        return *this;
    }

    FlatHashTable &operator=(FlatHashTable &&Other) noexcept(
        PropagateOnMoveAssignment::value || SlotAllocTraits::is_always_equal::value) {
        if (this != &Other) {
            clear();
            deallocateStorage();
            Hasher = std::move(Other.Hasher);
            Equal  = std::move(Other.Equal);
            if constexpr (PropagateOnMoveAssignment::value) {
                Alloc = std::move(Other.Alloc);
                stealFrom(std::move(Other));
            }
            else if constexpr (SlotAllocTraits::is_always_equal::value) {
                stealFrom(std::move(Other));
            }
            else if (Alloc == Other.Alloc) {
                // 分配器相等且不传播: 接管源存储后经"同一"分配器释放, 合法.
                stealFrom(std::move(Other));
            }
            else {
                // 分配器不相等且不传播: 禁止偷取(目标若接管源分配器分配的存储,
                // 释放会交给错误资源). 改为在目标分配器上按元素移动(不可移动时
                // 拷贝)重建, 源表元素逐个销毁并经源分配器释放存储.
                moveAssignMigrate(std::move(Other));
            }
        }
        return *this;
    }

    // ------------------------------------------------------------- 迭代器
    iterator begin() noexcept {
        iterator It(this, Slots);
        It.skipEmptyForward();
        return It;
    }

    const_iterator begin() const noexcept {
        const_iterator It(this, Slots);
        It.skipEmptyForward();
        return It;
    }

    const_iterator cbegin() const noexcept {
        return begin();
    }

    iterator end() noexcept {
        return iterator(this, BucketCount ? Slots + BucketCount : nullptr);
    }

    const_iterator end() const noexcept {
        return const_iterator(this, BucketCount ? Slots + BucketCount : nullptr);
    }

    const_iterator cend() const noexcept {
        return end();
    }

    reverse_iterator rbegin() noexcept {
        return reverse_iterator(end());
    }

    const_reverse_iterator rbegin() const noexcept {
        return const_reverse_iterator(end());
    }

    const_reverse_iterator crbegin() const noexcept {
        return rbegin();
    }

    reverse_iterator rend() noexcept {
        return reverse_iterator(begin());
    }

    const_reverse_iterator rend() const noexcept {
        return const_reverse_iterator(begin());
    }

    const_reverse_iterator crend() const noexcept {
        return rend();
    }

    // ------------------------------------------------------------- 容量
    [[nodiscard]] bool empty() const noexcept {
        return ElementCount == 0;
    }

    [[nodiscard]] size_type size() const noexcept {
        return ElementCount;
    }

    [[nodiscard]] size_type getMaxSize() const noexcept {
        return SlotAllocTraits::max_size(SlotAllocator{Alloc});
    }

    // ------------------------------------------------------------ 修改器
    void clear() noexcept {
        for (size_type I = 0; I < BucketCount; ++I) {
            if (isOccupiedSlot(I)) {
                destroySlot(I);
            }
        }
        ElementCount = 0;
        if (Slots) {
            resetGroups();
        }
    }

    std::pair<iterator, bool> insert(const value_type &Value) {
        return tryEmplace(Value.first, Value.second);
    }

    std::pair<iterator, bool> insert(value_type &&Value) {
        // value_type 的 key 是 const: 键只能拷贝(与 std 语义一致), 值移动。
        return tryEmplace(Value.first, std::move(Value.second));
    }

    template<typename P>
        requires std::is_constructible_v<value_type, P &&>
    std::pair<iterator, bool> insert(P &&Value) {
        if constexpr (infra::impl::IsPair<std::remove_cvref_t<P>>::value &&
                      std::is_same_v<std::remove_cvref_t<P>, std::pair<Key, T>>) {
            // pair<Key, T>(非 const 键): 键与值都直接移入槽位, 零临时。
            ensureCapacityForInsert();
            return tryEmplaceImpl(std::move(Value.first), std::move(Value.second));
        } else if constexpr (std::is_lvalue_reference_v<P> &&
                             infra::impl::IsPair<std::remove_cvref_t<P>>::value) {
            // 左值 pair: 键与值均拷贝(与 std::unordered_map 一致)。
            return tryEmplace(Value.first, Value.second);
        } else {
            // 其余可转换形态(异构 pair/tuple 等): 经 value_type 临时中转。
            value_type Tmp(std::forward<P>(Value));
            ensureCapacityForInsert();
            return tryEmplaceImpl(std::move(Tmp.first), std::move(Tmp.second));
        }
    }

    // (key, mapped) 双参形态: 零临时, 键/值直接转发进槽。
    template<typename K, typename V>
        requires std::is_constructible_v<Key, K &&> && std::is_constructible_v<T, V &&>
    std::pair<iterator, bool> emplace(K &&KeyValue, V &&Obj) {
        ensureCapacityForInsert();
        return tryEmplaceImpl(std::forward<K>(KeyValue), std::forward<V>(Obj));
    }

    template<typename... Args>
    std::pair<iterator, bool> emplace(Args &&... Args_) {
        if constexpr (std::is_constructible_v<std::pair<Key, T>, Args &&...>) {
            // 经非 const 键 pair 中转, 键/值均可移动(含 piecewise 形态)。
            return insert(std::pair<Key, T>(std::forward<Args>(Args_)...));
        } else {
            // 非常规形态: 经 value_type 临时构造(键为 const, 只能拷贝)。
            value_type Tmp(std::forward<Args>(Args_)...);
            ensureCapacityForInsert();
            return tryEmplaceImpl(std::move(Tmp.first), std::move(Tmp.second));
        }
    }

    template<typename... Args>
    std::pair<iterator, bool> tryEmplace(const key_type &KeyValue, Args &&... Args_) {
        ensureCapacityForInsert();
        return tryEmplaceImpl(KeyValue, std::forward<Args>(Args_)...);
    }

    template<typename... Args>
    std::pair<iterator, bool> tryEmplace(key_type &&KeyValue, Args &&... Args_) {
        ensureCapacityForInsert();
        return tryEmplaceImpl(std::move(KeyValue), std::forward<Args>(Args_)...);
    }

    template<typename M>
    std::pair<iterator, bool> insertOrAssign(const key_type &KeyValue, M &&Obj) {
        if (iterator It = find(KeyValue); It != end()) {
            It->second = std::forward<M>(Obj);
            return {It, false};
        }
        return {tryEmplace(KeyValue, std::forward<M>(Obj)).first, true};
    }

    template<typename M>
    std::pair<iterator, bool> insertOrAssign(key_type &&KeyValue, M &&Obj) {
        if (iterator It = find(KeyValue); It != end()) {
            It->second = std::forward<M>(Obj);
            return {It, false};
        }
        return {tryEmplace(std::move(KeyValue), std::forward<M>(Obj)).first, true};
    }

    // 异构键: Hash/KeyEqual 均透明时按 const K& 查找, 不构造临时 key。
    template<typename K, typename M>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    std::pair<iterator, bool> insertOrAssign(const K &KeyValue, M &&Obj) {
        if (iterator It = find(KeyValue); It != end()) {
            It->second = std::forward<M>(Obj);
            return {It, false};
        }
        // 未命中: 必须物化真实 key(异构键 → key_type 的转换可能为 explicit)。
        return {tryEmplace(key_type(KeyValue), std::forward<M>(Obj)).first, true};
    }

    iterator erase(const_iterator Pos) {
        if (Pos == cend()) [[unlikely]] {
            return end();
        }
        const auto Slot = static_cast<size_type>(Pos.Current - Slots);
        eraseSlot(Slot);
        iterator Next(this, Slots + Slot);
        Next.skipEmptyForward();
        return Next;
    }

    size_type erase(const key_type &KeyValue) {
        value_type *Found = findSlot(KeyValue);
        if (!Found) [[unlikely]] {
            return 0;
        }
        eraseSlot(static_cast<size_type>(Found - Slots));
        return 1;
    }

    // 异构键删除(条件与异构 find 相同)。
    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    size_type erase(const K &KeyValue) {
        value_type *Found = findSlotImpl(KeyValue);
        if (!Found) [[unlikely]] {
            return 0;
        }
        eraseSlot(static_cast<size_type>(Found - Slots));
        return 1;
    }

    // 按槽位顺序删除 [First, Last)。从右向左删除可保证当前元素以下的每个位置
    // 都不受影响，因此每次删除都命中区间内原本的元素。
    iterator erase(const_iterator First, const_iterator Last) {
        // 空区间（包括移动后空表上的 begin()==end()）直接返回，避免空指针减法。
        if (First == Last) [[unlikely]] {
            return iterator(this, const_cast<value_type *>(Last.Current));
        }
        const auto FirstPos = static_cast<size_type>(First.Current - Slots);
        const auto LastPos  = static_cast<size_type>(Last.Current - Slots);
        for (size_type P = LastPos; P > FirstPos; --P) {
            if (isOccupiedSlot(P - 1)) {
                eraseSlot(P - 1);
            }
        }
        iterator Result(this, Slots + FirstPos);
        Result.skipEmptyForward();
        return Result;
    }

    void swap(FlatHashTable &Other) noexcept(
        std::allocator_traits<Allocator>::is_always_equal::value) {
        using std::swap;
        swap(Hasher, Other.Hasher);
        swap(Equal, Other.Equal);
        if constexpr (PropagateOnSwap::value) {
            swap(Alloc, Other.Alloc);
        }
        swap(Slots, Other.Slots);
        swap(Groups, Other.Groups);
        swap(BucketCount, Other.BucketCount);
        swap(ElementCount, Other.ElementCount);
        swap(GrowthThreshold, Other.GrowthThreshold);
        swap(MaxLoadFactor, Other.MaxLoadFactor);
    }

    // --------------------------------------------------------------- 查找
    iterator find(const key_type &KeyValue) {
        value_type *Found = findSlot(KeyValue);
        return Found ? iterator(this, Found) : end();
    }

    const_iterator find(const key_type &KeyValue) const {
        const value_type *Found = findSlot(KeyValue);
        return Found ? const_iterator(this, Found) : cend();
    }

    // 异构键重载: Hash/KeyEqual 均透明(声明 is_transparent)时启用,
    // 以 StringView/const char* 等直接查找, 零临时 key 构造。
    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    iterator find(const K &KeyValue) {
        value_type *Found = findSlotImpl(KeyValue);
        return Found ? iterator(this, Found) : end();
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    const_iterator find(const K &KeyValue) const {
        const value_type *Found = findSlotImpl(KeyValue);
        return Found ? const_iterator(this, Found) : cend();
    }

    [[nodiscard]] bool contains(const key_type &KeyValue) const {
        return findSlot(KeyValue) != nullptr;
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    [[nodiscard]] bool contains(const K &KeyValue) const {
        return findSlotImpl(KeyValue) != nullptr;
    }

    [[nodiscard]] size_type count(const key_type &KeyValue) const {
        return contains(KeyValue) ? 1 : 0;
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    [[nodiscard]] size_type count(const K &KeyValue) const {
        return contains(KeyValue) ? 1 : 0;
    }

    mapped_type &at(const key_type &KeyValue) {
        value_type *Found = findSlot(KeyValue);
        if (!Found) [[unlikely]] {
            throwOutOfRangeException("FlatHashTable::at");
        }
        return Found->second;
    }

    const mapped_type &at(const key_type &KeyValue) const {
        const value_type *Found = findSlot(KeyValue);
        if (!Found) [[unlikely]] {
            throwOutOfRangeException("FlatHashTable::at");
        }
        return Found->second;
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    mapped_type &at(const K &KeyValue) {
        value_type *Found = findSlotImpl(KeyValue);
        if (!Found) [[unlikely]] {
            throwOutOfRangeException("FlatHashTable::at");
        }
        return Found->second;
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    const mapped_type &at(const K &KeyValue) const {
        const value_type *Found = findSlotImpl(KeyValue);
        if (!Found) [[unlikely]] {
            throwOutOfRangeException("FlatHashTable::at");
        }
        return Found->second;
    }

    // 键唯一: 等值区间要么空要么恰一个元素。
    std::pair<iterator, iterator> equal_range(const key_type &KeyValue) {
        iterator It = find(KeyValue);
        if (It == end()) {
            return {It, It};
        }
        iterator Next = It;
        ++Next;
        return {It, Next};
    }

    std::pair<const_iterator, const_iterator> equal_range(const key_type &KeyValue) const {
        const_iterator It = find(KeyValue);
        if (It == cend()) {
            return {It, It};
        }
        const_iterator Next = It;
        ++Next;
        return {It, Next};
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    std::pair<iterator, iterator> equal_range(const K &KeyValue) {
        iterator It = find(KeyValue);
        if (It == end()) {
            return {It, It};
        }
        iterator Next = It;
        ++Next;
        return {It, Next};
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    std::pair<const_iterator, const_iterator> equal_range(const K &KeyValue) const {
        const_iterator It = find(KeyValue);
        if (It == cend()) {
            return {It, It};
        }
        const_iterator Next = It;
        ++Next;
        return {It, Next};
    }

    mapped_type &operator[](const key_type &KeyValue) {
        return tryEmplace(KeyValue).first->second;
    }

    mapped_type &operator[](key_type &&KeyValue) {
        return tryEmplace(std::move(KeyValue)).first->second;
    }

    // ---------------------------------------------------------- 哈希策略
    [[nodiscard]] float getLoadFactor() const noexcept {
        return BucketCount
                   ? static_cast<float>(ElementCount) / static_cast<float>(BucketCount)
                   : 0.f;
    }

    [[nodiscard]] float getMaxLoadFactor() const noexcept {
        return MaxLoadFactor;
    }

    void setMaxLoadFactor(float ML) {
        if (!(ML > 0.f && ML <= 1.f)) [[unlikely]] {
            throwOutOfRangeException("FlatHashTable::setMaxLoadFactor");
        }
        MaxLoadFactor = ML;
        updateGrowthThreshold();
    }

    // Count 为桶数下限提示: 目标容量不足时扩容, 富余时可收缩; 空表 rehash(0)
    // 完全释放存储并回到惰性空状态。
    void rehash(size_type Count) {
        if (Count == 0 && ElementCount == 0) {
            // 空表 rehash(0): 完全释放, 回到惰性空状态(BucketCount 归零,
            // 否则 end() 会对空指针做指针运算)。
            clear();
            deallocateStorage();
            BucketCount     = 0;
            GrowthThreshold = 0;
            return;
        }
        Count = (std::max)(Count,
                           static_cast<size_type>(static_cast<double>(ElementCount) / MaxLoadFactor) + 1);
        const size_type Target = infra::impl::roundupPowerOfTwo(Count);
        if (Target != BucketCount) {
            rehashImpl(Target);
        }
    }

    void reserve(size_type Count) {
        rehash(static_cast<size_type>(static_cast<double>(Count) / MaxLoadFactor) + 1);
    }

    [[nodiscard]] size_type getBucketCount() const noexcept {
        return BucketCount;
    }

    [[nodiscard]] size_type getMaxBucketCount() const noexcept {
        return size_type{1} << (std::numeric_limits<size_type>::digits - 1);
    }

    [[nodiscard]] size_type getBucket(const key_type &KeyValue) const {
        // 惰性/moved-from 空表(BucketCount == 0): 返回 0, 避免 & (0 - 1) 下溢。
        return BucketCount ? (hashKey(KeyValue) & (BucketCount - 1)) : 0;
    }

    template<typename K>
        requires (infra::impl::IsTransparentLookupV<Hash, KeyEqual> &&
                  !std::is_same_v<std::remove_cvref_t<K>, key_type>)
    [[nodiscard]] size_type getBucket(const K &KeyValue) const {
        return BucketCount ? (infra::impl::mixHash(Hasher(KeyValue)) & (BucketCount - 1)) : 0;
    }

    [[nodiscard]] size_type getBucketSize(size_type N) const {
        size_type Count = 0;
        for (size_type I = 0; I < BucketCount; ++I) {
            if (isOccupiedSlot(I) && homeOfSlot(I) == N) {
                ++Count;
            }
        }
        return Count;
    }

    local_iterator begin(size_type N) {
        local_iterator It(this, Slots, N);
        It.advanceToMatch();
        return It;
    }

    const_local_iterator begin(size_type N) const {
        const_local_iterator It(this, Slots, N);
        It.advanceToMatch();
        return It;
    }

    const_local_iterator cbegin(size_type N) const {
        return begin(N);
    }

    local_iterator end(size_type N) noexcept {
        return local_iterator(this, BucketCount ? Slots + BucketCount : nullptr, N);
    }

    const_local_iterator end(size_type N) const noexcept {
        return const_local_iterator(this, BucketCount ? Slots + BucketCount : nullptr, N);
    }

    const_local_iterator cend(size_type N) const noexcept {
        return end(N);
    }

    [[nodiscard]] hasher getHasher() const {
        return Hasher;
    }

    [[nodiscard]] key_equal getKeyEqual() const {
        return Equal;
    }

    [[nodiscard]] allocator_type getAllocator() const noexcept {
        return Alloc;
    }

private:
    // --------------------------------------------------------------- 哈希
    // 终结器/指纹/掩码/2 的幂取整/分组运算等共享工具统一在
    // <infra/containers/impl/HashTableCommon.hpp>（infra::impl）。

    [[nodiscard]] size_type hashKey(const key_type &KeyValue) const {
        return infra::impl::mixHash(Hasher(KeyValue));
    }

    [[nodiscard]] bool isOccupiedSlot(size_type I) const noexcept {
        return Groups[I / GroupSize].get(I % GroupSize) != SIMDControlByte::EmptyByte;
    }

    [[nodiscard]] size_type homeOfSlot(size_type I) const {
        return hashKey(Slots[I].first) & (BucketCount - 1);
    }

    // ------------------------------------------------------------ 分配
    // 分配槽位数组（值在插入时惰性原地构造）与控制字节组；二者均来自用户分配器。
    void allocateStorage(size_type Count) noexcept(!GHasExceptionsFeature) {
        BucketCount                = infra::impl::roundupPowerOfTwo(Count);
        const size_type GroupCount = BucketCount / GroupSize;

        SlotAllocator SA{Alloc};
        GroupAllocator GA{Alloc};

        value_type *NewSlots         = nullptr;
        SIMDControlByte *NewGroups = nullptr;

#if HAS_EXCEPTIONS
        try {
            NewSlots = SlotAllocTraits::allocate(SA, BucketCount);
            NewGroups = GroupAllocTraits::allocate(GA, GroupCount);
            for (size_type I = 0; I < GroupCount; ++I) {
                GroupAllocTraits::construct(GA, NewGroups + I); // 默认构造 => 空
            }
        }
        catch (...) {
            if (NewGroups) {
                GroupAllocTraits::deallocate(GA, NewGroups, GroupCount);
            }
            if (NewSlots) {
                SlotAllocTraits::deallocate(SA, NewSlots, BucketCount);
            }
            throw;
        }
#else
        // 无异常模式: 分配失败即终止(构造阶段没有可恢复路径)。
        static_assert(std::is_nothrow_default_constructible_v<SIMDControlByte>);

        NewSlots = tryAllocate(SA, BucketCount);
        if (!NewSlots) {
            throwBadAllocException();
        }
        NewGroups = tryAllocate(GA, GroupCount);
        if (!NewGroups) {
            SlotAllocTraits::deallocate(SA, NewSlots, BucketCount);
            throwBadAllocException();
        }
        for (size_type I = 0; I < GroupCount; ++I) {
            GroupAllocTraits::construct(GA, NewGroups + I);
        }
#endif

        Slots  = NewSlots;
        Groups = NewGroups;
        updateGrowthThreshold();
    }

    void deallocateStorage() noexcept {
        if (Slots) {
            SlotAllocator SA{Alloc};
            SlotAllocTraits::deallocate(SA, Slots, BucketCount);
            Slots = nullptr;
        }
        if (Groups) {
            GroupAllocator GA{Alloc};
            const size_type GroupCount = BucketCount / GroupSize;
            for (size_type I = 0; I < GroupCount; ++I) {
                GroupAllocTraits::destroy(GA, Groups + I);
            }
            GroupAllocTraits::deallocate(GA, Groups, GroupCount);
            Groups = nullptr;
        }
    }

    void resetGroups() noexcept {
        for (size_type I = 0; I < BucketCount / GroupSize; ++I) {
            Groups[I] = SIMDControlByte{};
        }
    }

    void updateGrowthThreshold() noexcept {
        // 惰性空表: 阈值为 0, 首次插入即触发分配。
        if (BucketCount == 0) {
            GrowthThreshold = 0;
            return;
        }
        GrowthThreshold = static_cast<size_type>(static_cast<double>(BucketCount) * MaxLoadFactor);
        // 始终至少保留一个空槽，以保证探测能终止。
        if (GrowthThreshold >= BucketCount) {
            GrowthThreshold = BucketCount - 1;
        }
    }

    // 槽位生命周期 -----------------------------------------------------------
    template<typename K, typename... Args>
    void constructSlot(size_type Slot, K &&KeyValue, Args &&... Args_) {
        SlotAllocator SA{Alloc};
        SlotAllocTraits::construct(SA,
                                   Slots + Slot,
                                   std::piecewise_construct,
                                   std::forward_as_tuple(std::forward<K>(KeyValue)),
                                   std::forward_as_tuple(std::forward<Args>(Args_)...));
    }

    void destroySlot(size_type Slot) noexcept {
        SlotAllocator SA{Alloc};
        SlotAllocTraits::destroy(SA, Slots + Slot);
    }

    // 分配器传播策略（经 if constexpr 编译期分派） ------------------
    void copyAssignImpl(const FlatHashTable &Other) {
        if constexpr (PropagateOnCopyAssignment::value || SlotAllocTraits::is_always_equal::value) {
            // 分配器传播或恒等：直接拷贝构造再交换（强异常保证）。
            FlatHashTable Tmp(Other);
            swap(Tmp);
        }
        else {
            // 保留自身分配器；把 Other 的策略与元素拷贝进临时对象。
            FlatHashTable Tmp(0, Other.Hasher, Other.Equal, Alloc);
            Tmp.copyFrom(Other);
            swap(Tmp);
        }
    }

    // 查找/插入 --------------------------------------------------------------
    // 模板化核心: K = key_type 时与异构键共用同一探测路径。
    template<typename K>
    value_type *findSlotImpl(const K &KeyValue) const {
        // 移动后/惰性空表（BucketCount == 0）为合法空状态：所有查询等价于空表。
        if (BucketCount == 0) [[unlikely]] {
            return nullptr;
        }
        const size_type H          = infra::impl::mixHash(Hasher(KeyValue));
        const auto FP              = infra::impl::getFingerprintOf(H);
        const size_type Mask       = BucketCount - 1;
        const size_type GroupCount = BucketCount / GroupSize;
        size_type Group            = (H & Mask) / GroupSize;
        size_t Start               = (H & Mask) % GroupSize;

        for (size_type Probe = 0; Probe <= GroupCount; ++Probe) {
            const SIMDControlByte &G = Groups[Group];
            const MaskType Tail      = infra::impl::getTailMask(Start);

            // 指纹匹配即意味着槽位被占用，因此无需判空。
            MaskType Match = G.matchFingerprint(FP) & Tail;
            while (Match) {
                const auto Bit       = static_cast<size_t>(std::countr_zero(Match));
                const size_type Slot = Group * GroupSize + Bit;
                if (Equal(Slots[Slot].first, KeyValue)) [[likely]] {
                    return Slots + Slot;
                }
                Match &= static_cast<MaskType>(Match - 1);
            }

            if (G.matchEmpty() & Tail) [[unlikely]] {
                break;
            }

            Group = (Group + 1) & (GroupCount - 1);
            Start = 0;
        }
        return nullptr;
    }

    value_type *findSlot(const key_type &KeyValue) const {
        return findSlotImpl(KeyValue);
    }

    template<typename K, typename... Args>
    std::pair<iterator, bool> tryEmplaceImpl(K &&KeyValue, Args &&... Args_) noexcept(!GHasExceptionsFeature) {
        const size_type H          = hashKey(KeyValue);
        const auto FP              = infra::impl::getFingerprintOf(H);
        const size_type Mask       = BucketCount - 1;
        const size_type GroupCount = BucketCount / GroupSize;
        size_type Group            = (H & Mask) / GroupSize;
        size_t Start               = (H & Mask) % GroupSize;

        for (size_type Probe = 0; Probe <= GroupCount; ++Probe) {
            SIMDControlByte &G  = Groups[Group];
            const MaskType Tail = infra::impl::getTailMask(Start);

            MaskType Match = G.matchFingerprint(FP) & Tail;
            while (Match) {
                const auto Bit       = static_cast<size_t>(std::countr_zero(Match));
                const size_type Slot = Group * GroupSize + Bit;
                if (Equal(Slots[Slot].first, KeyValue)) {
                    return {iterator{this, Slots + Slot}, false};
                }
                Match &= static_cast<MaskType>(Match - 1);
            }

            const MaskType EmptyMask = G.matchEmpty() & Tail;
            if (EmptyMask) {
                const auto Bit       = static_cast<size_t>(std::countr_zero(EmptyMask));
                const size_type Slot = Group * GroupSize + Bit;
                constructSlot(Slot, std::forward<K>(KeyValue), std::forward<Args>(Args_)...);
                G.set(Bit, FP);
                ++ElementCount;
                return {iterator{this, Slots + Slot}, true};
            }

            Group = (Group + 1) & (GroupCount - 1);
            Start = 0;
        }
        throwOverFlowException("FlatHashTable: no empty slot");
    }

    // --------------------------------------------------------------- 删除
    // 向后移位删除：左移值以填补空洞（noexcept 可移动则移动，否则拷贝），并销毁
    // 末尾的被移动源值。不释放内存、不留墓碑。
    // Key 为 const 使槽位不能整体赋值: 移位改为 "构造临时值 → 销毁目标槽 →
    // 迁入"。移位是否可抛取决于 value_type 的移动/拷贝构造:
    //   * 快速路径(移动或拷贝 nothrow): 不可能抛出, 顺序构造/析构即可;
    //   * 慢速路径(两者皆可能抛): 迁入前先快照被删槽的原值; 迁入构造抛异常时
    //     用快照精确还原被删槽再抛出 —— 表状态与 erase 前完全一致(强保证),
    //     不会产生重复键或过期指纹。恢复构造本身再失败时无法维持
    //     "占用槽必有对象"不变式, 按容器惯例终止。
    static constexpr bool ShiftIsNoexcept =
        std::is_nothrow_constructible_v<value_type, value_type &&> ||
        std::is_nothrow_copy_constructible_v<value_type>;

    void eraseSlot(size_type Slot) {
        SlotAllocator   SA{Alloc};
        const size_type Mask = BucketCount - 1;

        size_type I = Slot;
        size_type J = (Slot + 1) & Mask;
        while (isOccupiedSlot(J)) {
            const size_type JH   = hashKey(Slots[J].first);
            const size_type Home = JH & Mask;
            if (((I - Home) & Mask) < ((J - Home) & Mask)) {
                if constexpr (ShiftIsNoexcept) {
                    // 快路径: 移动/拷贝均不抛, 无需异常恢复。
                    value_type Tmp(std::move_if_noexcept(Slots[J]));
                    destroySlot(I);
                    SlotAllocTraits::construct(SA, Slots + I, std::move_if_noexcept(Tmp));
                } else {
                    // 慢路径: 先快照被删槽原值(此步可抛: 表尚未变异), 迁入失败时
                    // 用它还原, 保持 erase 前状态。
                    value_type Orig(std::move_if_noexcept(Slots[I]));
                    value_type Tmp(std::move_if_noexcept(Slots[J]));
                    destroySlot(I);
                    try {
                        SlotAllocTraits::construct(SA, Slots + I, std::move_if_noexcept(Tmp));
                    }
                    catch (...) {
                        try {
                            SlotAllocTraits::construct(SA, Slots + I, std::move_if_noexcept(Orig));
                        }
                        catch (...) {
                            std::terminate();
                        }
                        throw;
                    }
                }
                Groups[infra::impl::getGroupIndexOf(I)].set(infra::impl::getSlotInGroup(I), infra::impl::getFingerprintOf(JH));
                I = J;
            }
            J = (J + 1) & Mask;
        }
        destroySlot(I);
        Groups[infra::impl::getGroupIndexOf(I)].set(infra::impl::getSlotInGroup(I), SIMDControlByte::EmptyByte);
        --ElementCount;
    }

    // ---------------------------------------------------------------- 重哈希
    void rehashImpl(size_type NewBucketCount) noexcept(!GHasExceptionsFeature) {
        NewBucketCount                = infra::impl::roundupPowerOfTwo(NewBucketCount);
        const size_type NewGroupCount = NewBucketCount / GroupSize;

        SlotAllocator SA{Alloc};
        GroupAllocator GA{Alloc};

        value_type *NewSlots            = nullptr;
        SIMDControlByte *NewGroups    = nullptr;

#if HAS_EXCEPTIONS
        try {
            NewSlots = SlotAllocTraits::allocate(SA, NewBucketCount);
            NewGroups = GroupAllocTraits::allocate(GA, NewGroupCount);
            for (size_type I = 0; I < NewGroupCount; ++I) {
                GroupAllocTraits::construct(GA, NewGroups + I);
            }
        }
        catch (...) {
            if (NewGroups) {
                GroupAllocTraits::deallocate(GA, NewGroups, NewGroupCount);
            }
            if (NewSlots) {
                SlotAllocTraits::deallocate(SA, NewSlots, NewBucketCount);
            }
            throw;
        }

        try {
            const size_type NewMask = NewBucketCount - 1;
            for (size_type I = 0; I < BucketCount; ++I) {
                if (!isOccupiedSlot(I)) {
                    continue;
                }
                const size_type H = hashKey(Slots[I].first);
                size_type S       = H & NewMask;
                while (NewGroups[S / GroupSize].get(S % GroupSize) != SIMDControlByte::EmptyByte) {
                    S = (S + 1) & NewMask;
                }
                SlotAllocTraits::construct(SA, NewSlots + S, std::move_if_noexcept(Slots[I]));
                NewGroups[S / GroupSize].set(S % GroupSize, infra::impl::getFingerprintOf(H));
            }
        }
        catch (...) {
            // 新组的控制字节精确记录了哪些新槽位已被构造。
            for (size_type I = 0; I < NewBucketCount; ++I) {
                if (NewGroups[I / GroupSize].get(I % GroupSize) != SIMDControlByte::EmptyByte) {
                    SlotAllocTraits::destroy(SA, NewSlots + I);
                }
            }
            for (size_type I = 0; I < NewGroupCount; ++I) {
                GroupAllocTraits::destroy(GA, NewGroups + I);
            }
            GroupAllocTraits::deallocate(GA, NewGroups, NewGroupCount);
            SlotAllocTraits::deallocate(SA, NewSlots, NewBucketCount);
            throw;
        }
#else
        // 无异常模式：所有可能失败的依赖必须在编译期 nothrow。
        static_assert(std::is_nothrow_invocable_v<Hash &, const Key &>,
                      "rehash requires noexcept hashKey when exceptions are disabled");
        static_assert(std::is_nothrow_default_constructible_v<SIMDControlByte>);

        size_type ConstructedGroups = 0;

        NewSlots = tryAllocate(SA, NewBucketCount);
        if (!NewSlots) {
            throwBadAllocException();
        }
        NewGroups = tryAllocate(GA, NewGroupCount);
        if (!NewGroups) {
            SlotAllocTraits::deallocate(SA, NewSlots, NewBucketCount);
            throwBadAllocException();
        }
        for (; ConstructedGroups < NewGroupCount; ++ConstructedGroups) {
            GroupAllocTraits::construct(GA, NewGroups + ConstructedGroups);
        }

        const size_type NewMask = NewBucketCount - 1;
        for (size_type I = 0; I < BucketCount; ++I) {
            if (!isOccupiedSlot(I)) {
                continue;
            }
            const size_type H = hashKey(Slots[I].first); // static_assert 已保证 nothrow
            size_type S       = H & NewMask;
            while (NewGroups[S / GroupSize].get(S % GroupSize) != SIMDControlByte::EmptyByte) {
                S = (S + 1) & NewMask;
            }
            SlotAllocTraits::construct(SA, NewSlots + S, std::move_if_noexcept(Slots[I]));
            NewGroups[S / GroupSize].set(S % GroupSize, infra::impl::getFingerprintOf(H));
        }
#endif

        // 提交：销毁旧值、交换数组、释放旧存储。
        value_type *OldSlots            = Slots;
        SIMDControlByte *OldGroups    = Groups;
        const size_type OldCount      = BucketCount;
        const size_type OldGroupCount = OldCount / GroupSize;

        for (size_type I = 0; I < OldCount; ++I) {
            if (isOccupiedSlot(I)) {
                SlotAllocTraits::destroy(SA, Slots + I);
            }
        }

        Slots       = NewSlots;
        Groups      = NewGroups;
        BucketCount = NewBucketCount;
        updateGrowthThreshold();

        for (size_type I = 0; I < OldGroupCount; ++I) {
            GroupAllocTraits::destroy(GA, OldGroups + I);
        }
        GroupAllocTraits::deallocate(GA, OldGroups, OldGroupCount);
        SlotAllocTraits::deallocate(SA, OldSlots, OldCount);
    }

    void ensureCapacityForInsert() {
        if (ElementCount + 1 > GrowthThreshold) [[unlikely]] {
            rehashImpl(BucketCount >= (std::numeric_limits<size_type>::max() >> 1)
                           ? BucketCount
                           : BucketCount * 2);
        }
    }

    // ------------------------------------------------------------- 所有权
    void copyFrom(const FlatHashTable &Other) {
#if !HAS_EXCEPTIONS
        static_assert(std::is_nothrow_invocable_v<Hash &, const Key &>,
                      "copyFrom requires noexcept hashKey when exceptions are disabled");
#endif
        // 拷贝语义包含 max_load_factor 策略。
        MaxLoadFactor = Other.MaxLoadFactor;
        if (Other.BucketCount == 0) {
            return; // 空表拷贝保持惰性: 不分配, BucketCount 保持 0。
        }
        allocateStorage(Other.BucketCount);
        PICTOR_TRY {
            SlotAllocator SA{Alloc};
            for (size_type I = 0; I < Other.BucketCount; ++I) {
                if (!Other.isOccupiedSlot(I)) {
                    continue;
                }
                const size_type H = hashKey(Other.Slots[I].first);
                size_type Slot    = H & (BucketCount - 1);
                while (isOccupiedSlot(Slot)) {
                    Slot = (Slot + 1) & (BucketCount - 1);
                }
                SlotAllocTraits::construct(SA, Slots + Slot, Other.Slots[I]);
                Groups[infra::impl::getGroupIndexOf(Slot)].set(infra::impl::getSlotInGroup(Slot), infra::impl::getFingerprintOf(H));
                ++ElementCount;
            }
        }
        PICTOR_CATCH_ALL {
            clear();
            deallocateStorage();
            PICTOR_RETHROW;
        }
    }

    void stealFrom(FlatHashTable &&Other) noexcept {
        Slots           = Other.Slots;
        Groups          = Other.Groups;
        BucketCount     = Other.BucketCount;
        ElementCount    = Other.ElementCount;
        GrowthThreshold = Other.GrowthThreshold;
        MaxLoadFactor   = Other.MaxLoadFactor;

        Other.Slots           = nullptr;
        Other.Groups          = nullptr;
        Other.BucketCount     = 0;
        Other.ElementCount    = 0;
        Other.GrowthThreshold = 0;
    }

    // 移动赋值 · 分配器不相等且不传播: 在目标分配器上重建存储并按元素移动
    // (不可移动时拷贝)迁入; 源表元素逐个销毁、源存储经源分配器释放 —— 与
    // 标准容器的 POCMA=false 语义一致, 杜绝跨分配器偷取导致的错误释放.
    void moveAssignMigrate(FlatHashTable &&Other) {
        // 与 stealFrom 一致: 迁移语义携带 max_load_factor 策略。
        MaxLoadFactor = Other.MaxLoadFactor;
        if (Other.BucketCount == 0) {
            // 源为空: 目标保持惰性空状态, 仅释放源残留存储。
            Other.clear();
            Other.deallocateStorage();
            return;
        }
        allocateStorage(Other.BucketCount);
        PICTOR_TRY {
            SlotAllocator SA{Alloc};
            for (size_type I = 0; I < Other.BucketCount; ++I) {
                if (!Other.isOccupiedSlot(I)) {
                    continue;
                }
                const size_type H = hashKey(Other.Slots[I].first);
                size_type Slot    = H & (BucketCount - 1);
                while (isOccupiedSlot(Slot)) {
                    Slot = (Slot + 1) & (BucketCount - 1);
                }
                SlotAllocTraits::construct(SA, Slots + Slot, std::move_if_noexcept(Other.Slots[I]));
                Groups[infra::impl::getGroupIndexOf(Slot)].set(infra::impl::getSlotInGroup(Slot), infra::impl::getFingerprintOf(H));
                ++ElementCount;
            }
        }
        PICTOR_CATCH_ALL {
            // 目标表回滚(源表未受影响, 保持强保证).
            clear();
            deallocateStorage();
            PICTOR_RETHROW;
        }
        Other.clear();          // 经源分配器销毁全部元素
        Other.deallocateStorage(); // 经源分配器释放存储
    }

private:
    Hash Hasher;
    KeyEqual Equal;
    Allocator Alloc;

    value_type *Slots           = nullptr; // 连续值存储，惰性构造
    SIMDControlByte *Groups   = nullptr; // 16 槽控制字节组
    size_type BucketCount     = 0;
    size_type ElementCount    = 0;
    size_type GrowthThreshold = 0;
    float MaxLoadFactor       = 0.875f;
};

template<typename Key, typename T, typename Hash, typename KeyEqual, typename Allocator>
void swap(FlatHashTable<Key, T, Hash, KeyEqual, Allocator> &L,
          FlatHashTable<Key, T, Hash, KeyEqual, Allocator> &R) noexcept(noexcept(L.swap(R))) {
    L.swap(R);
}

} // namespace infra

#endif //PICTOR_FLATHASHTABLE_H
