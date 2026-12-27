#pragma once
// Registry.hpp — 全局类型注册表(declare / define / resolve 三阶段)。
//
// declare: 占位壳(身份先于内容), 立即返回稳定指针 —— 互相引用的类型先拿
//          到对方壳; define: 并入编译期算好的内容(不解析边); resolve: 统一
//          解析边、校验、拓扑、一次性发布(release + epoch), 消费者经监听器
//          增量烘焙, 只看到一致快照。
//
// 线程契约: declare/define/resolve/registerModule/unloadModule 持写锁;
// findByName/findByHash/allTypes/shape 发布后免锁读(注册期与查询期不并发)。

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <infra/common/Exception.hpp>
#include <infra/reflect/TypeId.hpp>
#include <infra/reflect/TypeMeta.hpp>
#include <infra/reflect/TypeShape.hpp>
#include <infra/reflect/Value.hpp>

namespace infra {

/**
 * @brief 一次 resolve 的发布结果(消费者增量烘焙的输入)
 */
struct ResolveReport {
    std::vector<const TypeMeta *> Published;   // 本批新发布的类型(拓扑序)
    uint64_t Epoch = 0;                        // 发布纪元(单调递增)
};

/**
 * @brief 一次模块卸载的结果
 */
struct UnloadReport {
    std::vector<const TypeMeta *> Removed;     // 被摘除的类型
    size_t ModuleCount = 0;                    // 被摘除的模块数
};

/**
 * @brief 全局类型注册表(进程级单例)
 */
class TypeRegistry {
public:
    static TypeRegistry &instance() {
        static TypeRegistry Registry;
        return Registry;
    }

    // ───────────────────────── 阶段 1: declare ─────────────────────────

    /**
     * @brief 声明一个类型(占位壳, 立即返回稳定指针)
     * @param Id 类型身份
     * @return 稳定 TypeMeta 指针(池地址, 永不变)
     * @note 同名同 ABI 重复声明幂等返回既有壳; 同名异 ABI 是硬错误(DLL 混用)
     */
    TypeMeta *declare(TypeId Id) {
        std::scoped_lock Lock(WriteLock);
        if (const auto It = NameIndex.find(Id.QualifiedName); It != NameIndex.end()) {
            if (It->second->Id.AbiTag != Id.AbiTag) {
                throwInvalidArgumentException(std::source_location::current(),
                                              "reflect: duplicate type '{}' with mismatched abiTag",
                                              Id.QualifiedName);
            }
            return It->second;
        }
        Pool.emplace_back();
        TypeMeta &Meta = Pool.back();
        Meta.Id = std::move(Id);
        Meta.DeclaredAt = NextOrder++;
        Meta.IsFullyDefined = false;
        NameIndex.emplace(Meta.Id.QualifiedName, &Meta);
        HashIndex.emplace(Meta.Id.Hash, &Meta);
        Dirty.push_back(&Meta);
        return &Meta;
    }

    // ───────────────────────── 阶段 2: define ─────────────────────────

    /**
     * @brief 并入类型内容(成员/ops/属性; 不解析边)
     * @param Shell declare 返回的壳
     * @param Meta 完整内容(Id 与壳一致)
     */
    void define(TypeMeta *Shell, TypeMeta &&Meta) {
        std::scoped_lock Lock(WriteLock);
        if (!Shell) {
            throwInvalidArgumentException(std::source_location::current(),
                                          "reflect: define() requires a declared shell");
        }
        const uint32_t DeclaredOrder = Shell->DeclaredAt;
        *Shell = std::move(Meta);
        Shell->DeclaredAt = DeclaredOrder;
        Shell->IsFullyDefined = true;
    }

    // ───────────────────────── 阶段 3: resolve ─────────────────────────

    /**
     * @brief 解析并发布: 先排空静态注册队列, 再解析边、校验、拓扑、发布
     * @return 发布报告(幂等; 无待处理时为空调)
     * @note 注册器(静态初始化期)只登记 thunk; 本函数在引导期统一执行,
     *       此时全部 inline static 已初始化完毕
     */
    ResolveReport resolve() {
        drainPendingRegistrars();
        ResolveReport Report;
        std::vector<TypeMeta *> Batch;
        {
            std::scoped_lock Lock(WriteLock);
            Batch.reserve(Dirty.size());
            for (TypeMeta *Meta : Dirty) {
                resolveEdges(Meta);
                validate(Meta);
                Batch.push_back(Meta);
            }
            orderBatch(Batch);
            for (TypeMeta *Meta : Batch) {
                Order.push_back(Meta);
            }
            Dirty.clear();
            ++Epoch;
            Report.Published.assign(Batch.begin(), Batch.end());
            Report.Epoch = Epoch;
        }
        notifyListeners(Report);
        return Report;
    }

    /**
     * @brief 引导入口: 语义同 resolve(显式命名, 供宿主启动时调用)
     */
    ResolveReport bootstrap() {
        return resolve();
    }

    // ───────────────────────── 查询(发布后免锁读) ─────────────────────────

    /**
     * @brief 按限定名查找
     * @param QualifiedName 限定名
     * @return 类型指针(未注册返回 nullptr)
     */
    [[nodiscard]] const TypeMeta *findByName(std::string_view QualifiedName) const {
        const auto It = NameIndex.find(std::string(QualifiedName));
        return It == NameIndex.end() ? nullptr : It->second;
    }

    /**
     * @brief 按哈希查找
     * @param Hash 限定名哈希
     * @return 类型指针(未注册返回 nullptr)
     */
    [[nodiscard]] const TypeMeta *findByHash(uint64_t Hash) const {
        const auto It = HashIndex.find(Hash);
        return It == HashIndex.end() ? nullptr : It->second;
    }

    /**
     * @brief 全部已发布类型(拓扑序)
     */
    [[nodiscard]] std::span<const TypeMeta *const> allTypes() const {
        return Order;
    }

    [[nodiscard]] size_t typeCount() const noexcept {
        return Order.size();
    }

    // ───────────────────────── 形状驻留 ─────────────────────────

    /**
     * @brief 驻留编译期形状节点(去重, 返回稳定索引)
     * @param Node 编译期形状节点树
     * @return 驻留索引
     * @note 注册期调用(内部加锁)
     */
    uint32_t internShape(const impl::ShapeNode &Node) {
        std::scoped_lock Lock(WriteLock);
        return internShapeUnlocked(Node);
    }

    /**
     * @brief 按索引读形状
     * @param Index 驻留索引
     * @return 形状引用
     */
    [[nodiscard]] const TypeShape &shape(uint32_t Index) const {
        if (Index >= Shapes.size()) {
            throwOutOfRangeException(std::source_location::current(),
                                     "reflect: shape index {} out of range", Index);
        }
        return Shapes[Index];
    }

    // ───────────────────────── 模块 ─────────────────────────

    /**
     * @brief 注册模块(自由函数/类型挂载容器; 注册期调用)
     * @param Module 模块元信息
     * @note 索引键 = 限定名(Namespaces 逐层拼接 + "::" + Name);
     *       不同命名空间下的同名模块可同时注册、互不冲突。
     */
    void registerModule(ModuleMeta &&Module) {
        std::scoped_lock Lock(WriteLock);
        ModuleIndex.emplace(moduleKeyOf(Module), Modules.size());
        Modules.push_back(std::move(Module));
    }

    /**
     * @brief 按名查模块(未指定命名空间的旧注册按短名; 精确匹配优先)
     * @param Name 模块名(短名或限定名)
     * @return 模块指针(未注册返回 nullptr)
     * @note 不同命名空间下存在同名模块时按短名查询返回首个 ——
     *       消歧请使用 findModuleQualified
     */
    [[nodiscard]] const ModuleMeta *findModule(std::string_view Name) const {
        const auto It = ModuleIndex.find(std::string(Name));
        if (It != ModuleIndex.end())
            return &Modules[It->second];
        for (const ModuleMeta &M : Modules) {
            if (M.Name == Name)
                return &M;
        }
        return nullptr;
    }

    /**
     * @brief 按限定名查模块(消歧: "pictor::demo::demo_math")
     */
    [[nodiscard]] const ModuleMeta *findModuleQualified(std::string_view Qualified) const {
        const auto It = ModuleIndex.find(std::string(Qualified));
        return It == ModuleIndex.end() ? nullptr : &Modules[It->second];
    }

    [[nodiscard]] size_t moduleCount() const noexcept {
        return Modules.size();
    }

    /**
     * @brief 按下标读模块元信息(与 moduleCount 配合遍历)
     * @param Index 下标(须小于 moduleCount)
     * @return 模块指针
     * @note Modules 为 deque 存储: 指针跨注册保持稳定(无重分配失效)
     */
    [[nodiscard]] const ModuleMeta *moduleAt(size_t Index) const {
        if (Index >= Modules.size()) {
            throwOutOfRangeException(std::source_location::current(),
                                     "reflect: module index {} out of range", Index);
        }
        return &Modules[Index];
    }

    // ───────────────────────── 静态注册队列与事件 ─────────────────────────

    /**
     * @brief 登记静态初始化期注册 thunk(供 ReflectRegistrar 使用)
     * @param Register 执行 declare+define 的无参 thunk
     * @param QualifiedName 类型限定名(诊断用)
     * @note resolve()/bootstrap() 排空本队列
     */
    void addPendingRegistrar(void (*Register)(), std::string_view QualifiedName) {
        std::scoped_lock Lock(WriteLock);
        Pending.push_back({Register, QualifiedName});
    }

    /**
     * @brief 订阅发布事件(消费者增量烘焙入口)
     * @param Fn 回调(锁外执行)
     * @return 监听令牌
     */
    uint64_t addListener(std::function<void(const ResolveReport &)> Fn) {
        std::scoped_lock Lock(WriteLock);
        const uint64_t Token = ++NextToken;
        Listeners.push_back({Token, std::move(Fn)});
        return Token;
    }

    void removeListener(uint64_t Token) {
        std::scoped_lock Lock(WriteLock);
        std::erase_if(Listeners, [Token](const ListenerEntry &Entry) {
            return Entry.Token == Token;
        });
    }

    // ───────────────────────── 卸载与调试 ─────────────────────────

    /**
     * @brief 摘除指定模块注册的全部类型与模块记录
     * @param Module 模块名
     * @return 卸载报告
     * @note 池内存保留(指针失效但惰性); 消费者须先拆除对外的引用
     */
    UnloadReport unloadModule(std::string_view ModuleName) {
        std::scoped_lock Lock(WriteLock);
        UnloadReport Report;
        std::erase_if(Modules, [&](const ModuleMeta &M) {
            if (moduleKeyOf(M) == ModuleName || M.Name == ModuleName) {
                ++Report.ModuleCount;
                return true;
            }
            return false;
        });
        ModuleIndex.clear();
        for (size_t Index = 0; Index < Modules.size(); ++Index) {
            ModuleIndex.emplace(moduleKeyOf(Modules[Index]), Index);
        }
        for (auto It = NameIndex.begin(); It != NameIndex.end();) {
            if (It->second->Id.Module == ModuleName) {
                Report.Removed.push_back(It->second);
                It = NameIndex.erase(It);
            } else {
                ++It;
            }
        }
        for (auto It = HashIndex.begin(); It != HashIndex.end();) {
            if (It->second->Id.Module == ModuleName) {
                It = HashIndex.erase(It);
            } else {
                ++It;
            }
        }
        std::erase_if(Order, [&](const TypeMeta *Meta) {
            return Meta == nullptr || Meta->Id.Module == ModuleName;
        });
        return Report;
    }

    /**
     * @brief 清空注册表(仅测试用; 生产环境注册表随进程常驻)
     */
    void debugReset() {
        std::scoped_lock Lock(WriteLock);
        Pool.clear();
        NameIndex.clear();
        HashIndex.clear();
        Shapes.clear();
        ShapeIndex.clear();
        Dirty.clear();
        Order.clear();
        Modules.clear();
        ModuleIndex.clear();
        Pending.clear();
        ++Epoch;
    }

private:
    struct PendingEntry {
        void (*Register)();
        std::string_view QualifiedName;
    };

    struct ListenerEntry {
        uint64_t Token;
        std::function<void(const ResolveReport &)> Fn;
    };

    // 模块限定键: Namespaces 逐层拼接 + "::" + Name(空命名空间 = Name, 向后兼容)
    [[nodiscard]] static std::string moduleKeyOf(const ModuleMeta &M) {
        std::string Key;
        for (const std::string &Ns : M.Namespaces) {
            Key += Ns;
            Key += "::";
        }
        Key += M.Name;
        return Key;
    }

    uint32_t internShapeUnlocked(const impl::ShapeNode &Node) {
        const uint64_t Key = shapeKeyOf(Node);
        if (const auto It = ShapeIndex.find(Key); It != ShapeIndex.end()) {
            return It->second;
        }
        const uint32_t Index = static_cast<uint32_t>(Shapes.size());
        TypeShape &Slot = Shapes.emplace_back();
        Slot.Kind = Node.Kind;
        Slot.Width = Node.Width;
        Slot.IsSigned = Node.IsSigned;
        Slot.IsConst = Node.IsConst;
        Slot.LeafHash = Node.LeafHash;
        Slot.Container = Node.Container;
        ShapeIndex.emplace(Key, Index);
        if (Node.Pointee) {
            // 递归可能触发 Shapes 扩容使 Slot 引用失效, 必须按索引重取
            const uint32_t Sub = internShapeUnlocked(*Node.Pointee);
            Shapes[Index].Pointee = Sub;
        }
        return Index;
    }

    void drainPendingRegistrars() {
        std::vector<PendingEntry> Todo;
        {
            std::scoped_lock Lock(WriteLock);
            Todo.swap(Pending);
        }
        for (const PendingEntry &Entry : Todo) {
            Entry.Register();
        }
    }

    // 收集形状树中全部叶子哈希(UserClass/Enum), 供依赖/校验使用
    void collectLeafHashes(uint32_t ShapeIndexValue, std::vector<uint64_t> &Out) const {
        if (ShapeIndexValue == GNoShape || ShapeIndexValue >= Shapes.size()) {
            return;
        }
        const TypeShape &Slot = Shapes[ShapeIndexValue];
        if (Slot.Kind == ETypeKind::UserClass || Slot.Kind == ETypeKind::Enum) {
            bool Seen = false;
            for (uint64_t Hash : Out) {
                if (Hash == Slot.LeafHash) {
                    Seen = true;
                    break;
                }
            }
            if (!Seen) {
                Out.push_back(Slot.LeafHash);
            }
        }
        if (Slot.Pointee != GNoShape) {
            collectLeafHashes(Slot.Pointee, Out);
        }
    }

    void collectDependency(uint32_t ShapeIndexValue, std::vector<uint32_t> &Out) {
        if (ShapeIndexValue == GNoShape) {
            return;
        }
        for (uint32_t Existing : Out) {
            if (Existing == ShapeIndexValue) {
                return;
            }
        }
        Out.push_back(ShapeIndexValue);
    }

    void resolveEdges(TypeMeta *Meta) {
        for (ConstructorMeta &Ctor : Meta->Constructors) {
            for (ParamMeta &Param : Ctor.Params) {
                collectDependency(Param.Shape, Meta->Dependencies);
            }
        }
        for (OverloadGroup &Group : Meta->Methods) {
            for (MethodMeta &Method : Group.Overloads) {
                for (ParamMeta &Param : Method.Params) {
                    collectDependency(Param.Shape, Meta->Dependencies);
                }
                collectDependency(Method.ReturnShape, Meta->Dependencies);
            }
        }
        for (FieldMeta &Field : Meta->Fields) {
            collectDependency(Field.Shape, Meta->Dependencies);
        }
        for (BaseMeta &Base : Meta->Bases) {
            Base.Target = findByHash(Base.BaseId.Hash);
            if (!Base.Target) {
                Meta->ValidationErrors.push_back(
                    "unregistered base type: " + Base.BaseId.QualifiedName);
            }
        }
        // 未注册的叶子依赖 → 校验警告
        for (uint32_t Dependency : Meta->Dependencies) {
            std::vector<uint64_t> Leaves;
            collectLeafHashes(Dependency, Leaves);
            for (uint64_t Leaf : Leaves) {
                if (HashIndex.find(Leaf) == HashIndex.end()) {
                    Meta->ValidationErrors.push_back(
                        "unregistered dependency leaf (hash=" + std::to_string(Leaf) + ")");
                }
            }
        }
    }

    void validate(TypeMeta *Meta) {
        // 字段重名
        for (size_t I = 0; I < Meta->Fields.size(); ++I) {
            for (size_t J = I + 1; J < Meta->Fields.size(); ++J) {
                if (Meta->Fields[I].Name == Meta->Fields[J].Name) {
                    Meta->ValidationErrors.push_back("duplicate field: " + Meta->Fields[I].Name);
                }
            }
        }
        // 组内签名擦除后同形 → 歧义
        for (OverloadGroup &Group : Meta->Methods) {
            for (size_t I = 0; I < Group.Overloads.size(); ++I) {
                for (size_t J = I + 1; J < Group.Overloads.size(); ++J) {
                    if (erasedSignatureOf(Group.Overloads[I]) ==
                        erasedSignatureOf(Group.Overloads[J])) {
                        Meta->ValidationErrors.push_back(
                            "ambiguous overloads in group: " + Group.Name);
                    }
                }
            }
        }
        // 借用返回 + 全值参 → 悬空风险
        for (OverloadGroup &Group : Meta->Methods) {
            for (MethodMeta &Method : Group.Overloads) {
                bool AllValues = true;
                for (ParamMeta &Param : Method.Params) {
                    if (Param.Storage != EStorageKind::Value) {
                        AllValues = false;
                        break;
                    }
                }
                if (Method.ReturnStorage == EStorageKind::Borrow && AllValues &&
                    !Method.Params.empty()) {
                    Meta->ValidationErrors.push_back(
                        "borrow return of value-only params in: " + Group.Name);
                }
            }
        }
        // 抽象类不生成构造器
        if (hasTrait(Meta->Traits, ETraitFlag::Abstract) && !Meta->Constructors.empty()) {
            Meta->ValidationErrors.push_back("abstract type with constructors (ignored)");
            Meta->Constructors.clear();
        }
        // 枚举必须带枚举桥
        if (Meta->Kind == ETypeKind::Enum &&
            (!Meta->Ops.ToUnderlying || !Meta->Ops.FromUnderlying)) {
            Meta->ValidationErrors.push_back("enum without underlying bridge: " + Meta->Name);
        }
        // 元数区间 + 默认字面量解析
        for (OverloadGroup &Group : Meta->Methods) {
            for (MethodMeta &Method : Group.Overloads) {
                uint32_t FirstDefault = static_cast<uint32_t>(Method.Params.size());
                for (size_t Index = 0; Index < Method.Params.size(); ++Index) {
                    ParamMeta &Param = Method.Params[Index];
                    if (Param.HasDefault) {
                        FirstDefault = std::min(FirstDefault, static_cast<uint32_t>(Index));
                        parseDefaultLiteral(Param);
                    }
                }
                Method.MinArity = FirstDefault;
                Method.MaxArity = static_cast<uint32_t>(Method.Params.size());
            }
        }
        Meta->IsValidated = true;
    }

    std::vector<uint32_t> erasedSignatureOf(const MethodMeta &Method) const {
        std::vector<uint32_t> Signature;
        Signature.reserve(Method.Params.size());
        for (const ParamMeta &Param : Method.Params) {
            Signature.push_back(Param.Shape);
        }
        return Signature;
    }

    void parseDefaultLiteral(ParamMeta &Param) {
        const auto Text = Param.Attributes.get<std::string>("default");
        if (!Text || Param.Shape == GNoShape || Param.Shape >= Shapes.size()) {
            return;
        }
        const TypeShape &Slot = Shapes[Param.Shape];
        switch (Slot.Kind) {
            case ETypeKind::Int:
            case ETypeKind::UInt:
            case ETypeKind::Float: {
                const double Value = std::strtod(Text->c_str(), nullptr);
                Param.DefaultLiteral = Slot.Kind == ETypeKind::Float
                                           ? AttributeValue{Value}
                                           : AttributeValue{static_cast<int64_t>(Value)};
                break;
            }
            case ETypeKind::Bool:
                Param.DefaultLiteral = AttributeValue{*Text == "true" || *Text == "1"};
                break;
            case ETypeKind::String:
            case ETypeKind::StringView:
            case ETypeKind::CString:
                Param.DefaultLiteral = AttributeValue{*Text};
                break;
            case ETypeKind::Enum: {
                if (const TypeMeta *EnumMeta = findByHash(Param.LeafType.Hash)) {
                    for (const EnumValueMeta &Value : EnumMeta->Enumerators) {
                        if (Value.Name == *Text) {
                            Param.DefaultLiteral = AttributeValue{Value.Value};
                            return;
                        }
                    }
                }
                Param.DefaultLiteral = AttributeValue{static_cast<int64_t>(0)};
                break;
            }
            default:
                break;  // 复合类型默认值: 留空, 调用期按"无默认"处理
        }
    }

    // 拓扑排序(Kahn; 环内按声明序, 附警告)
    void orderBatch(std::vector<TypeMeta *> &Batch) {
        std::unordered_map<TypeMeta *, size_t> InBatch;
        for (size_t Index = 0; Index < Batch.size(); ++Index) {
            InBatch.emplace(Batch[Index], Index);
        }
        std::vector<std::vector<TypeMeta *>> Successors(Batch.size());
        std::vector<int32_t> InDegree(Batch.size(), 0);
        for (size_t Index = 0; Index < Batch.size(); ++Index) {
            std::vector<uint64_t> Leaves;
            for (uint32_t Dependency : Batch[Index]->Dependencies) {
                collectLeafHashes(Dependency, Leaves);
            }
            for (BaseMeta &Base : Batch[Index]->Bases) {
                Leaves.push_back(Base.BaseId.Hash);
            }
            for (uint64_t Leaf : Leaves) {
                const auto It = HashIndex.find(Leaf);
                if (It == HashIndex.end()) {
                    continue;
                }
                const auto TargetIt = InBatch.find(It->second);
                if (TargetIt != InBatch.end() && TargetIt->second != Index) {
                    Successors[Index].push_back(It->second);
                    ++InDegree[TargetIt->second];
                }
            }
        }
        std::vector<TypeMeta *> Ordered;
        Ordered.reserve(Batch.size());
        std::vector<size_t> Queue;
        for (size_t Index = 0; Index < Batch.size(); ++Index) {
            if (InDegree[Index] == 0) {
                Queue.push_back(Index);
            }
        }
        while (!Queue.empty()) {
            const size_t Index = Queue.back();
            Queue.pop_back();
            Ordered.push_back(Batch[Index]);
            for (TypeMeta *Successor : Successors[Index]) {
                const size_t Target = InBatch[Successor];
                if (--InDegree[Target] == 0) {
                    Queue.push_back(Target);
                }
            }
        }
        if (Ordered.size() != Batch.size()) {
            // 环: 剩余按声明序收尾(两趟注册已保证内容完整, 环不阻断发布)
            for (TypeMeta *Meta : Batch) {
                bool Placed = false;
                for (TypeMeta *Done : Ordered) {
                    if (Done == Meta) {
                        Placed = true;
                        break;
                    }
                }
                if (!Placed) {
                    Ordered.push_back(Meta);
                    Meta->ValidationErrors.push_back("dependency cycle (kept declare order)");
                }
            }
        }
        Batch = std::move(Ordered);
    }

    void notifyListeners(const ResolveReport &Report) {
        std::vector<ListenerEntry> Snapshot;
        {
            std::scoped_lock Lock(WriteLock);
            Snapshot = Listeners;
        }
        for (const ListenerEntry &Entry : Snapshot) {
            Entry.Fn(Report);
        }
    }

    std::mutex WriteLock;
    std::deque<TypeMeta> Pool;                    // 稳定池: 指针永不变
    std::unordered_map<std::string, TypeMeta *> NameIndex;
    std::unordered_map<uint64_t, TypeMeta *> HashIndex;
    std::vector<TypeShape> Shapes;
    std::unordered_map<uint64_t, uint32_t> ShapeIndex;
    std::vector<TypeMeta *> Dirty;
    std::vector<const TypeMeta *> Order;
    std::deque<ModuleMeta> Modules;               // deque: 指针跨注册保持稳定
    std::unordered_map<std::string, size_t> ModuleIndex;
    std::vector<PendingEntry> Pending;
    std::vector<ListenerEntry> Listeners;
    uint64_t NextToken = 0;
    uint64_t Epoch = 0;
    uint32_t NextOrder = 0;
};

/**
 * @brief 按类型查注册表(懒查找, 无缓存)
 * @tparam Ty 目标类型
 * @return 类型指针(未注册返回 nullptr)
 */
template <typename Ty>
[[nodiscard]] const TypeMeta *metaOf() {
    return TypeRegistry::instance().findByHash(typeHashOf<Ty>());
}

} // namespace infra
