//
// MemoryAllocator.hpp — 内存分配器外部统一入口 (AllocatorFacade)
//
// 本头文件是外部系统使用 infra 内存分配器的唯一推荐入口:
//   * AllocatorFacade   — 统一静态门面: 分配/释放(生命周期变体)、realloc、
//                         帧号、预热、统计、观测器绑定;
//   * 内部系统封装        — VirtualMemory(reserve/commit/decommit/release)、
//                         PageAllocator(acquirePages/releasePages)、
//                         CentralPool(统计)、ThreadCache(冲刷/保留字节)、
//                         MemoryTracker(事件跟踪/报告冲刷);
//   * EngineAllocator   — STL 容器分配器适配器;
//   * EngineMemoryResource — std::pmr::memory_resource 适配器.
//
// 引擎管线等内部实现位于 infra/memory/detail/ (本目录外部唯一公开头文件
// 即为本文件 MemoryAllocator.hpp)。
//

#ifndef PICTOR_MEMORYALLOCATOR_HPP
#define PICTOR_MEMORYALLOCATOR_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory_resource>
#include <typeinfo>
#include <vector>

#include <infra/memory/detail/MemoryAllocEngine.hpp>
#include <infra/memory/detail/MemoryVisibility.hpp>

namespace infra{

/**
 * @brief 统一分配器门面：对外暴露的静态分配/释放入口, 并封装各内部系统.
 * @note 全部接口线程安全; 首次调用前可用 configure() 配置运行时参数.
 */
class AllocatorFacade {
public:
    using RuntimeStats = mem::MemoryAllocatorEngine::RuntimeStats;

    // ============================ 配置 ======================================

    /**
     * @brief 在首次运行时使用之前配置分配器.
     * @param
     *     - Config  const AllocatorConfig&  运行时分配器选项.
     * @usage
     *     - 在引擎启动阶段、任何内存分配调用之前调用.
     * @return
     *     - void
     */
    static void configure(const AllocatorConfig &Config) {
        mem::MemoryAllocatorEngine::configureBeforeFirstUse(Config);
    }

    // ============================ 分配 ======================================

    /**
     * @brief 从统一分配器管线中分配内存块.
     * @param
     *     - Size        size_t   请求的字节数.
     *     - Alignment   size_t   要求的 Alignment(须为 2 的幂, 上限 1MB;
     *                            超限按分配失败处理).
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     *     - ZeroMemory  bool          用户数据是否应被零填充.
     *     - IsNoThrow   bool          失败时返回 nullptr 而非抛出异常.
     * @usage
     *     - 作为需要跟踪分配的引擎系统的默认入口使用.
     * @return
     *     - void*  用户数据指针.除非 IsNoThrow 为 true，失败时抛出 std::bad_alloc.
     */
    [[nodiscard]] static void *allocate(
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0,
        const bool          ZeroMemory = false,
        const bool          IsNoThrow  = false) {
        return allocateWithLifetime<AllocationLifetime::Default>(Size, Alignment, ResourceId, ZeroMemory, IsNoThrow);
    }

    /**
     * @brief 以编译期决定的 transient/persistent 生命周期分配内存.
     * @param
     *     - Size        size_t   请求的字节数.
     *     - Alignment   size_t   要求的对齐值.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     *     - ZeroMemory  bool          用户数据是否应被零填充.
     *     - IsNoThrow   bool          失败时返回 nullptr 而非抛出异常.
     * @usage
     *     - 供 default/transient/persistent 入口点使用的内部门面辅助函数.
     * @return
     *     - void*  用户数据指针.
     */
    template<AllocationLifetime Lifetime>
    [[nodiscard]] static void *allocateWithLifetime(
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0,
        const bool          ZeroMemory = false,
        const bool          IsNoThrow  = false) {
        AllocationDescriptor Descriptor;
        Descriptor.Size         = Size;
        Descriptor.Alignment    = Alignment;
        Descriptor.IsZeroMemory = ZeroMemory;
        Descriptor.IsNoThrow    = IsNoThrow;
        Descriptor.ResourceId   = ResourceId;

        void* Ptr = mem::MemoryAllocatorEngine::Self().allocateWithLifetime<Lifetime>(Descriptor);
        if (!Ptr && !Descriptor.IsNoThrow) {
            throwBadAllocException();
        }

        return Ptr;
    }

    /**
     * @brief 以 nothrow 语义分配内存.
     * @param
     *     - Size        size_t   请求的字节数.
     *     - Alignment   size_t   要求的对齐值.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     *     - ZeroMemory  bool          用户数据是否应被零填充.
     * @usage
     *     - 当调用方需要"失败返回 null"而非异常的行为时使用.
     * @return
     *     - void*  用户数据指针；分配失败时返回 nullptr.
     */
    [[nodiscard]] static void *allocateNoThrow(
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0,
        const bool          ZeroMemory = false) noexcept {
        return allocate(Size, Alignment, ResourceId, ZeroMemory, true);
    }

    /**
     * @brief 释放由 AllocatorFacade::allocate 分配的内存块.
     * @param
     *     - Ptr         void*         allocate 返回的指针.
     *     - Size        size_t   最初请求的 Size.
     *     - Alignment   size_t   最初的 Alignment.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     * @usage
     *     - 始终传入与分配时相同的 Size/Alignment 元数据.
     * @note L4: 释放路径经页表反查真实归属, 错尺寸释放安全(不泄漏/不污染);
     *       但 Release 构建无 header 元数据, 错尺寸释放的统计事件以调用方
     *       尺寸计账, CurrentBytes 等字节口径为近似值(调试守卫构建下以
     *       header 真实尺寸计账, 精确平衡).
     * @return
     *     - void
     */
    static void deallocate(
        void*               Ptr,
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0) noexcept {
        deallocateWithLifetime<AllocationLifetime::Default>(
                                                            Ptr,
                                                            Size,
                                                            Alignment,
                                                            ResourceId);
    }

    /**
     * @brief 无尺寸释放: 供 operator delete / 丢失尺寸元数据的场景使用.
     * @param Ptr void*  待释放指针(可为 nullptr, 安全 no-op).
     * @usage 常规路径仍应使用 deallocate() 以获得最优性能; 本入口经页表
     *        反查真实 size class(小对象)或按指针反查 dedicated 表, 无法
     *        识别无效指针时静默丢弃.
     * @note L4: 统计口径 —— Release 构建以块尺寸近似计账; 调试守卫构建下
     *        以 header 真实请求尺寸计账. M1: 守卫构建下已释放块(header
     *        Magic 失效)被拒绝并广播 DoubleFree 事件, 不再二次入链.
     */
    static void deallocateUnknown(void* Ptr) noexcept {
        if (!Ptr) {
            return;
        }
        mem::MemoryAllocatorEngine::Self().deallocateUnknown(Ptr);
    }

    /**
     * @brief 重新分配内存：等价于 malloc 语义的 realloc.
     * @param
     *     - Ptr         void*        现有分配(可为 nullptr，等价于 allocate).
     *     - OldSize     size_t  原分配大小(Ptr 为 nullptr 时忽略).
     *     - NewSize     size_t  新大小(0 等价于释放后返回 nullptr).
     *     - Alignment   size_t  对齐(需与原分配一致).
     *     - ResourceId  std::uint32_t 资源分组 id.
     *     - IsNoThrow   bool         失败时返回 nullptr 而非抛异常.
     * @usage
     *     - 新旧尺寸落在同一 size class 且对齐不变时原地返回(O(1)),
     *       否则分配新块、拷贝 min(Old,New) 字节并释放旧块.
     * @note H2: 快/慢路径之前先校验指针归属(野指针/已释放指针一律失败关闭,
     *       不再"原地成功"返回悬空指针); 调试守卫构建下同时校验 OldSize
     *       不超出分配时记录的真实请求尺寸, 防止 memcpy 越界读旧块.
     * @note L9: 本接口不携带生命周期参数, 新块与旧块均按 Default 生命周期
     *       处理(生命周期仅为路由提示, 不影响正确性; dedicated 释放侧仍按
     *       分配时记录的 Record.Lifetime 决策缓存).
     * @return
     *     - void*  新指针(可能等于 Ptr).
     */
    [[nodiscard]] static void *reallocate(
        void*               Ptr,
        const size_t        OldSize,
        const size_t        NewSize,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0,
        const bool          IsNoThrow  = false) {
        if (!Ptr) {
            return allocate(NewSize, Alignment, ResourceId, false, IsNoThrow);
        }

        if (NewSize == 0) {
            deallocate(Ptr, OldSize, Alignment, ResourceId);
            return nullptr;
        }

        // H2: 先验证源指针归属与旧尺寸(守卫构建下), 再决定快/慢路径:
        // 野指针、已释放指针或虚报的 OldSize 一律失败关闭.
        if (!mem::MemoryAllocatorEngine::Self().validateReallocSource(Ptr, OldSize)) {
            if (!IsNoThrow) {
                throwBadAllocException();
            }
            return nullptr;
        }

        // 快路径：同一 size class 且对齐不变 → 原地返回.
        if (Alignment <= mem::SmallBlockAlignment &&
            OldSize != 0 &&
            OldSize <= mem::MaxSmallAllocation &&
            NewSize <= mem::MaxSmallAllocation) {
            const std::uint16_t OldClass = mem::sizeToClassIndex(OldSize);
            const std::uint16_t NewClass = mem::sizeToClassIndex(NewSize);
            if (OldClass != InvalidSizeClass && OldClass == NewClass) {
                // 同步调试守卫头中的请求尺寸与后置守卫(守卫关闭时为空操作):
                // 否则后续按 NewSize 释放会误报 GuardCorruption / UAF.
                mem::MemoryAllocatorEngine::Self().notifyInPlaceRealloc(Ptr, NewSize);
                return Ptr;
            }
        }

        void* NewPtr = allocate(NewSize, Alignment, ResourceId, false, true);
        if (!NewPtr) {
            if (!IsNoThrow) {
                throwBadAllocException();
            }
            return nullptr;
        }

        std::memcpy(NewPtr, Ptr, std::min(OldSize, NewSize));
        deallocate(Ptr, OldSize, Alignment, ResourceId);
        return NewPtr;
    }

    /**
     * @brief 使用编译期生命周期分派来释放内存.
     * @param
     *     - Ptr         void*         由对应分配路径返回的指针.
     *     - Size        size_t   最初请求的 Size.
     *     - Alignment   size_t   最初的 Alignment.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     * @usage
     *     - 供 default/transient/persistent 释放 API 使用的内部门面辅助函数.
     * @return
     *     - void
     */
    template<AllocationLifetime Lifetime>
    static void deallocateWithLifetime(
        void*               Ptr,
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0) noexcept {
        if (!Ptr) {
            return;
        }

        AllocationDescriptor Descriptor;
        Descriptor.Size       = Size;
        Descriptor.Alignment  = Alignment;
        Descriptor.ResourceId = ResourceId;
        mem::MemoryAllocatorEngine::Self().deallocateWithLifetime<Lifetime>(Ptr, Descriptor);
    }

    /**
     * @brief 分配标记为 transient/热生命周期的内存.
     * @param
     *     - Size        size_t   请求的字节数.
     *     - Alignment   size_t   要求的 Alignment.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     *     - ZeroMemory  bool          用户数据是否应被零填充.
     *     - IsNoThrow   bool          失败时返回 nullptr 而非抛异常.
     * @usage
     *     - 用于帧内或短生命周期对象，以优先走快速复用路径.
     * @return
     *     - void*  用户数据指针.
     */
    [[nodiscard]] static void *allocateTransient(
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0,
        const bool          ZeroMemory = false,
        const bool          IsNoThrow  = false) {
        return allocateWithLifetime<AllocationLifetime::Transient>(Size, Alignment, ResourceId, ZeroMemory, IsNoThrow);
    }

    /**
     * @brief 分配标记为 persistent/长生命周期的内存.
     * @param
     *     - Size        size_t   请求的字节数.
     *     - Alignment   size_t   要求的 Alignment.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     *     - ZeroMemory  bool          用户数据是否应被零填充.
     *     - IsNoThrow   bool          失败时返回 nullptr 而非抛异常.
     * @usage
     *     - 用于长生命周期的资源，以减少 TLS 缓存污染.
     * @return
     *     - void*  用户数据指针.
     */
    [[nodiscard]] static void *allocatePersistent(
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0,
        const bool          ZeroMemory = false,
        const bool          IsNoThrow  = false) {
        return allocateWithLifetime<AllocationLifetime::Persistent>(Size, Alignment, ResourceId, ZeroMemory, IsNoThrow);
    }

    /**
     * @brief 释放由 allocateTransient() 分配的内存.
     * @param
     *     - Ptr         void*         allocateTransient() 返回的指针.
     *     - Size        size_t   最初请求的 Size.
     *     - Alignment   size_t   最初的 Alignment.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     * @usage
     *     - 与 allocateTransient() 配对使用，以保持生命周期提示一致.
     * @return
     *     - void
     */
    static void deallocateTransient(
        void*               Ptr,
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0) noexcept {
        deallocateWithLifetime<AllocationLifetime::Transient>(Ptr, Size, Alignment, ResourceId);
    }

    /**
     * @brief 释放由 allocatePersistent() 分配的内存.
     * @param
     *     - Ptr         void*         allocatePersistent() 返回的指针.
     *     - Size        size_t   最初请求的 Size.
     *     - Alignment   size_t   最初的 Alignment.
     *     - ResourceId  std::uint32_t 可选的资源分组 id.
     * @usage
     *     - 与 allocatePersistent() 配对使用，以保持生命周期提示一致.
     * @return
     *     - void
     */
    static void deallocatePersistent(
        void*               Ptr,
        const size_t        Size,
        const size_t        Alignment  = alignof(std::max_align_t),
        const std::uint32_t ResourceId = 0) noexcept {
        deallocateWithLifetime<AllocationLifetime::Persistent>(Ptr, Size, Alignment, ResourceId);
    }

    // ============================ 生命周期 ==================================

    /**
     * @brief 显式冲刷并释放当前线程的 Cache.
     * @param
     *     - none
     * @usage
     *     - 在长生命周期进程的工作线程关闭时调用.
     * @return
     *     - void
     */
    static void onThreadExit() noexcept {
        mem::MemoryAllocatorEngine::Self().onThreadExit();
    }

    /**
     * @brief 显式将延迟释放(UAF quarantine)冲刷到分配器后端.
     * @param
     *     - none
     * @usage
     *     - 在需要确定性释放的帧边界或测试检查点处很有用.
     * @return
     *     - void
     */
    static void flushDeferredFrees() noexcept {
        mem::MemoryAllocatorEngine::Self().flushDeferredFrees();
    }

    /**
     * @brief 设置注入到分配元数据中的当前 Frame id.
     * @param
     *     - Frame  std::uint32_t  帧号.
     * @usage
     *     - 在每帧游戏逻辑分配之前更新一次.
     * @return
     *     - void
     */
    static void setCurrentFrame(const std::uint32_t Frame) noexcept {
        mem::MemoryAllocatorEngine::Self().setCurrentFrame(Frame);
    }

    /**
     * @brief 返回当前帧号.
     * @return
     *     - std::uint32_t  当前帧号.
     */
    [[nodiscard]] static std::uint32_t getCurrentFrame() noexcept {
        return mem::MemoryAllocatorEngine::Self().getCurrentFrame();
    }

    /**
     * @brief 为启动或关卡切换的尖峰批量预热分配器类.
     * @param
     *     - Requests  const std::vector<MemoryPrewarmRequest>&  一批预热请求.
     * @usage
     *     - 在加载阶段执行，以预触碰 span 并减少首次使用的卡顿.
     * @return
     *     - size_t  成功执行的预热分配数量.
     */
    [[nodiscard]] static size_t prewarm(const std::vector<MemoryPrewarmRequest> &Requests) {
        return mem::MemoryAllocatorEngine::Self().prewarm(Requests);
    }

    /**
     * @brief 读取对诊断面板有用的运行时分配器计数器.
     * @param
     *     - none
     * @usage
     *     - 定期轮询以观察 quarantine 压力与 dedicated Cache 占用.
     * @return
     *     - RuntimeStats  当前分配器运行时计数器.
     */
    [[nodiscard]] static RuntimeStats getStats() {
        return mem::MemoryAllocatorEngine::Self().getRuntimeStats();
    }

    // ============================ 观测 ======================================

    /**
     * @brief 将 Observer 绑定到全局内存 Event 总线.
     * @param
     *     - Observer  ObserverType&  实现了 onMemoryEvent() 的 Observer 实例.
     * @usage
     *     - 无需修改分配器基础设施即可绑定统计/泄漏/性能分析模块.
     * @note 必须在任何内存分配发生之前绑定: 中途绑定会使此前经 turbo
     *       快路径分配的块不在观测口径内(统计/泄漏计数缺失, 释放侧产生
     *       "未知指针"), 且 Observer 实例在解绑前必须保持存活.
     * @return
     *     - void
     */
    template<typename ObserverType>
    static void bindObserver(ObserverType &Observer) {
        mem::MemoryAllocatorEngine::Self().getEventBus().bind(Observer);
    }

    /**
     * @brief 将 Observer 从全局内存 Event 总线解绑.
     * @param
     *     - Observer  ObserverType&  先前绑定的 Observer 实例.
     * @usage
     *     - 在子系统关闭时调用，以避免悬空回调.
     * @return
     *     - void
     */
    template<typename ObserverType>
    static void unbindObserver(ObserverType &Observer) {
        mem::MemoryAllocatorEngine::Self().getEventBus().unbind(Observer);
    }

    /**
     * @brief 访问全局内存 Event 总线.
     * @param
     *     - none
     * @usage
     *     - 通过此 API 绑定统计、泄漏和性能分析观测器.
     * @return
     *     - MemoryEventBus&  共享的 Event 总线实例.
     */
    [[nodiscard]] static MemoryEventBus &getEventBus() {
        return mem::MemoryAllocatorEngine::Self().getEventBus();
    }

    // ================== 内部系统外部封装: VirtualMemory ======================

    /** @brief 操作系统系统页大小. */
    [[nodiscard]] static size_t getSystemPageSize() noexcept {
        return mem::VirtualMemory::getSystemPageSize();
    }

    /** @brief 大页(HugePage)大小; 系统不支持时为 0. */
    [[nodiscard]] static size_t getHugePageSize() noexcept {
        return mem::VirtualMemory::getHugePageSize();
    }

    /**
     * @brief 向 OS 保留一段虚拟地址空间(不提交物理页).
     * @param
     *     - Bytes      size_t    请求字节数(向上对齐到页).
     *     - HugePage   bool      是否优先使用大页.
     *     - NumaNode   int32_t   NUMA 节点偏好; 负数表示默认.
     * @return
     *     - mem::VirtualRegion  保留的地址空间; 失败时 isValid()==false.
     */
    [[nodiscard]] static mem::VirtualRegion reserveVirtualRegion(
        const size_t  Bytes,
        const bool    HugePage = false,
        const int32_t NumaNode = -1) noexcept {
        return mem::VirtualMemory::reserve(Bytes, HugePage, NumaNode);
    }

    /** @brief 提交保留地址空间中的物理页. */
    static bool commitVirtualMemory(mem::VirtualRegion &Region, const size_t Offset, const size_t Bytes) noexcept {
        return mem::VirtualMemory::commit(Region, Offset, Bytes);
    }

    /** @brief 归还已提交的物理页(地址空间保留). */
    static bool decommitVirtualMemory(mem::VirtualRegion &Region, const size_t Offset, const size_t Bytes) noexcept {
        return mem::VirtualMemory::decommit(Region, Offset, Bytes);
    }

    /** @brief 释放保留的虚拟地址空间. */
    static void releaseVirtualRegion(mem::VirtualRegion &Region) noexcept {
        mem::VirtualMemory::release(Region);
    }

    // ================== 内部系统外部封装: PageAllocator ======================

    /** @brief 分配器内部页大小(通常等于系统页大小). */
    [[nodiscard]] static size_t getPageSize() noexcept {
        return mem::MemoryAllocatorEngine::Self().getPageSize();
    }

    /**
     * @brief 从内部分片页分配器切出连续 PageCount 页.
     * @param
     *     - PageCount  size_t  请求页数(>0).
     * @usage
     *     - 供需要页对齐/页粒度大块内存的子系统(纹理流、大缓冲)使用.
     * @return
     *     - mem::PageSpan  页 span; 失败时 isValid()==false.
     */
    [[nodiscard]] static mem::PageSpan acquirePages(const size_t PageCount) {
        return mem::MemoryAllocatorEngine::Self().acquirePages(PageCount);
    }

    /** @brief 归还 acquirePages() 取得的页 span. */
    static void releasePages(const mem::PageSpan &Span) noexcept {
        mem::MemoryAllocatorEngine::Self().releasePages(Span);
    }

    // ================== 内部系统外部封装: CentralPool ========================

    /**
     * @brief 中央池 page->span 映射与 span 对象池统计.
     * @return
     *     - mem::CentralPool::PageToSpanPoolStats  聚合统计.
     */
    [[nodiscard]] static mem::CentralPool::PageToSpanPoolStats getCentralPoolStats() {
        return mem::MemoryAllocatorEngine::Self().getCentralPoolStats();
    }

    // ================== 内部系统外部封装: ThreadCache ========================

    /** @brief 冲刷当前线程缓存(deferred 全部回流中央池并 trim 到预算). */
    static void flushCurrentThreadCache() noexcept {
        mem::ThreadCacheRegistry::onThreadIdle();
    }

    /** @brief 当前线程 ThreadCache 保留字节数(无缓存时为 0, 不创建). */
    [[nodiscard]] static size_t getCurrentThreadCacheBytes() noexcept {
        return mem::MemoryAllocatorEngine::Self().getCurrentThreadCacheBytes();
    }

    /** @brief 当前线程 ThreadCache deferred 保留字节数(无缓存时为 0, 不创建). */
    [[nodiscard]] static size_t getCurrentThreadCacheDeferredBytes() noexcept {
        return mem::MemoryAllocatorEngine::Self().getCurrentThreadCacheDeferredBytes();
    }

    // ================== 内部系统外部封装: MemoryTracker ======================

    /**
     * @brief 将一条内存事件注入全局 MemoryTracker(时间线/统计/泄漏检测).
     * @param
     *     - Event  const MemoryEvent&  事件.
     * @usage
     *     - 引擎自身事件已自动广播; 本接口供外部 hook(如 new/delete 包装)
     *       或子系统把自定义事件并入同一份跟踪报告.
     * @return
     *     - void
     */
    static void trackMemoryEvent(const MemoryEvent &Event) {
        MemoryTracker::global().onMemoryEvent(Event);
    }

    /**
     * @brief 把全局 MemoryTracker 报告冲刷为 JSON 文件.
     * @param
     *     - Path  const std::filesystem::path&  输出路径.
     * @return
     *     - bool  报告成功写入时为 true.
     */
    [[nodiscard]] static bool flushMemoryTrackerReport(const std::filesystem::path &Path) {
        return MemoryTracker::global().flushToFile(Path);
    }

    /**
     * @brief 绑定轻量统计观测器(分配/释放计数、峰值字节).
     * @param
     *     - Observer  MemoryStatisticsObserver&  统计观测器.
     * @return
     *     - void
     */
    static void bindMemoryStatisticsObserver(MemoryStatisticsObserver &Observer) {
        bindObserver(Observer);
    }

    /**
     * @brief 绑定泄漏检测观测器(存活分配映射).
     * @param
     *     - Observer  MemoryLeakDetectorObserver&  泄漏检测观测器.
     * @return
     *     - void
     */
    static void bindLeakDetectorObserver(MemoryLeakDetectorObserver &Observer) {
        bindObserver(Observer);
    }
};

/**
 * @brief STL 容器分配器适配器: 把 std::vector/unordered_map 等路由到
 *        AllocatorFacade.
 * @usage
 *     - std::vector<int, EngineAllocator<int> > Values;
 */
template<typename Ty>
class EngineAllocator {
public:
    using value_type = Ty;

    /**
     * @brief 默认构造 STL 适配器分配器.
     * @param
     *     - none
     * @usage
     *     - 作为 std 容器的分配器实参使用.
     * @return
     *     - void
     */
    constexpr EngineAllocator() noexcept = default;

    template<typename Other>
    constexpr EngineAllocator(const EngineAllocator<Other> &) noexcept {
    }

    /**
     * @brief 为 STL 容器分配连续的带类型存储.
     * @param
     *     - count  size_t  元素数量.
     * @usage
     *     - 在增长过程中由 STL 容器内部调用.
     * @return
     *     - Ty*  带类型存储指针.
     */
    [[nodiscard]] Ty *allocate(const size_t count) {
        // 溢出防护: count * sizeof(Ty) 回绕会导致少分配 + 越界写.
        if (count > std::numeric_limits<size_t>::max() / sizeof(Ty)) {
            throwBadAllocException();
        }

        const size_t bytes = count * sizeof(Ty);
        void*        Ptr   = AllocatorFacade::allocate(bytes, alignof(Ty));
        return static_cast<Ty *>(Ptr);
    }

    /**
     * @brief 释放由此分配器先前分配的带类型存储.
     * @param
     *     - Ptr    Ty*          存储指针.
     *     - count  size_t  元素数量.
     * @usage
     *     - 在收缩/析构过程中由 STL 容器内部调用.
     * @return
     *     - void
     */
    void deallocate(Ty* Ptr, const size_t count) noexcept {
        AllocatorFacade::deallocate(Ptr, count * sizeof(Ty), alignof(Ty));
    }

    template<typename Other>
    [[nodiscard]] constexpr bool operator==(const EngineAllocator<Other> &) const noexcept {
        return true;
    }

    template<typename Other>
    [[nodiscard]] constexpr bool operator!=(const EngineAllocator<Other> &) const noexcept {
        return false;
    }
};

class EngineMemoryResource final : public std::pmr::memory_resource {
protected:
    [[nodiscard]] void *do_allocate(const size_t bytes, const size_t Alignment) override {
        return AllocatorFacade::allocate(bytes, Alignment);
    }

    void do_deallocate(void* Ptr, const size_t bytes, const size_t Alignment) override {
        AllocatorFacade::deallocate(Ptr, bytes, Alignment);
    }

    [[nodiscard]] bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override {
        // 门面为无状态全局分配器: 所有 EngineMemoryResource 实例语义等价,
        // 恒等比较使 pmr 容器跨实例 move/splice 可以窃取缓冲区
        // (否则会退化为逐元素拷贝).
        // L7: 仅对同类型实例判等 —— 与其他 memory_resource 实现(如
        // monotonic_buffer_resource)判等会让容器在无关分配器间 splice
        // 缓冲区, 语义错误.
        return typeid(other) == typeid(EngineMemoryResource);
    }
};
} // namespace infra

#endif //PICTOR_MEMORYALLOCATOR_HPP
